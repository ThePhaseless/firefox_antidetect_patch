/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Whether the exit of a context has IPv6, and whether it has IPv4, are two facts: the launch's for a
// context that goes out of this machine, the proxy's for a context that has one.
// The tables are those of the pure functions (the value of network.trr.stealth.roads
// as a string, the fact of the launch as a bool) and of the pref reader around them. The suite is
// StealthDeclaredNetwork, which the candidate's gtest filter runs.

#include "../../base/StealthExitFamily.h"
#include "../../base/StealthRoute.h"
#include <initializer_list>

#include "../../base/StealthIPv6Literal.h"
#include "DNSPacket.h"
#include "HttpConnectionBase.h"
#include "gtest/gtest.h"
#include "StealthSessionResolver.h"
#include "mozilla/Maybe.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/net/DNS.h"
#include "nsHttpConnectionInfo.h"
#include "nsIDNSRecord.h"
#include "nsIProtocolProxyService.h"
#include "nsNetCID.h"
#include "nsProxyInfo.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"

using namespace mozilla::net;
using mozilla::Preferences;

namespace {

constexpr const char* kRoads = "network.trr.stealth.roads";

// The roads pref as it was, put back at the end of a test.
struct ContextLists {
  nsAutoCString mRoads;
  bool mHadRoads;
  ContextLists()
      : mHadRoads(NS_SUCCEEDED(Preferences::GetCString(kRoads, mRoads))) {}
  ~ContextLists() { Put(kRoads, mHadRoads, mRoads); }
  static void Put(const char* aName, bool aHad, const nsACString& aValue) {
    if (aHad) {
      Preferences::SetCString(aName, aValue);
    } else {
      Preferences::ClearUser(aName);
    }
  }
};

struct Row {
  uint32_t mContext;
  const char* mRoads;
  bool mLaunchHasIPv6;
  bool mExpected;
};

// A context with no proxy of its own takes the launch; a proxied one takes the
// family tokens of its own entry and the launch does not matter. Every entry
// with a type carries socks5,name,address, which these rows do not
// distinguish. An entry with no type is the direct line of the machine, no
// proxy of the context that has it: the launch decides.
const Row kRows[] = {
    // Nothing declared in the roads: the launch decides, for every context.
    {0, "", true, true},
    {0, "", false, false},
    {7, "", true, true},
    {7, "", false, false},
    // An entry with no type (the direct line) says nothing for a context that
    // has no proxy of its own, whatever families it lists: the launch decides.
    // The entry of 7 without IPv6, the entry "*" without IPv6, and the entry of
    // 7 with IPv6 under a launch without (the direction the other two do not
    // prove).
    {7, "7=v4", true, true},
    {7, "7=v4", false, false},
    {7, "*=v4", true, true},
    {7, "7=v4,v6:2001:db8::1", false, false},
    // A proxied context: IPv6 when its entry has the token v6, whatever the
    // launch has.
    {7, "7=socks5,name,address,v4,v6:2001:db8::1", true, true},
    {7, "7=socks5,name,address,v4,v6:2001:db8::1", false, true},
    {7, "7=socks5,name,address,v4", true, false},
    {7, "7=socks5,name,address,v4", false, false},
    // A typed entry with no form token is the road nothing was measured on:
    // it is not malformed, so its own families are read and the launch's are
    // not (a malformed value would have given the launch's).
    {7, "7=socks5,v4", true, false},
    {7, "7=socks5,v4", false, false},
    {7, "7=http,v6:2001:db8::1", false, true},
    {7, "7=http,v6:2001:db8::1", true, true},
    // The one next to it is not touched.
    {8, "7=socks5,name,address,v4", true, true},
    {8, "7=socks5,name,address,v4", false, false},
    {7, "7=socks5,name,address,v4,v6:2001:db8::1;8=socks5,name,address,v4", false, true},
    {8, "7=socks5,name,address,v4,v6:2001:db8::1;8=socks5,name,address,v4", true, false},
    // The entry "*" is the proxy of the launch, no context's own: a context with no
    // entry of its own takes the launch's fact, whatever the star entry says,
    // in both directions: a star with IPv6 does not give it to a launch with
    // none, and a star without IPv6 does not take it from a launch that has it.
    // Without the rule the star would be the own entry of every context.
    {0, "*=socks5,name,address,v4,v6:2001:db8::1", false, false},
    {7, "*=socks5,name,address,v4,v6:2001:db8::1", false, false},
    {7, "*=socks5,name,address,v4,v6:2001:db8::1", true, true},
    {7, "*=socks5,name,address,v4", false, false},
    {7, "*=socks5,name,address,v4", true, true},
    {0, "*=socks5,name,address,v4", true, true},
    {0, "*=socks5,name,address,v4", false, false},
    // The own proxy of a context next to the star: its own entry decides, and
    // the family tokens of the star entry are not read for it.
    {7, "*=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4", true, false},
    {7, "*=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4", false, false},
    {7, "*=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1", false, true},
    {7, "*=socks5,name,address,v4;7=socks5,name,address,v4,v6:2001:db8::1", false, true},
    {7, "*=v4;7=socks5,name,address,v4,v6:2001:db8::1", false, true},
    {8, "*=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4", false, false},
    {8, "*=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4", true, true},
    // The default context is "0" in the roads.
    {0, "0=socks5,name,address,v4", true, false},
    {0, "0=socks5,name,address,v4,v6:2001:db8::1", false, true},
    // A value with garbage in it (a key that is no canonical id, a word that
    // is no token) is malformed and gives no road to any context: the launch
    // decides. A reader that skipped the garbage would answer from the entry of
    // 7, so every launch here is the one that differs from it. How severe the
    // reader is is covered in TestStealthRoute.cpp, AMalformedListGivesNoRoadToAnyContext
    // (key that is no canonical id, unknown or repeated token, two kinds of
    // proxy, entry with no family, space, empty
    // entry or token, repeated key).
    {7, "7=socks5,name,address,v4,v6:2001:db8::1;07=socks5,name,address,v4", false, false},
    {7, "7=socks5,name,address,v4;x=socks5,name,address,v4,v6:2001:db8::1", true, true},
    {7, "x=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1", false, false},
    {7, "7=socks5,name,address,v4,v6:2001:db8::1,x", false, false},
};

}  // namespace

TEST(StealthDeclaredNetwork, TheExitOfAContextIsTheProxysOrTheLaunchs)
{
  for (const Row& row : kRows) {
    EXPECT_EQ(StealthExitHasIPv6ForTests(row.mContext, nsDependentCString(row.mRoads),
                                 row.mLaunchHasIPv6),
              row.mExpected)
        << "context " << row.mContext << " roads [" << row.mRoads
        << "] launch " << row.mLaunchHasIPv6;
  }
}

namespace {

// The twin of the table above, for IPv4: the rows of the same shape; an entry has the token v4 unless its exit has no IPv4, and always v6.
const Row kRows4[] = {
    // Nothing declared in the roads: the launch decides, for every context.
    {0, "", true, true},
    {0, "", false, false},
    {7, "", false, false},
    // An entry with no type (the direct line) says nothing for a context that has
    // no proxy of its own, whatever families it lists: the launch decides.
    {7, "7=v6:2001:db8::1", true, true},
    {7, "7=v6:2001:db8::1", false, false},
    {7, "*=v6:2001:db8::1", true, true},
    {7, "7=v4,v6:2001:db8::1", false, false},
    // A proxied context: IPv4 when its entry has the token v4, whatever the launch has.
    {7, "7=socks5,name,address,v4,v6:2001:db8::1", true, true},
    {7, "7=socks5,name,address,v4,v6:2001:db8::1", false, true},
    {7, "7=socks5,name,address,v6:2001:db8::1", true, false},
    {7, "7=socks5,name,address,v6:2001:db8::1", false, false},
    // A typed entry with no form token is a road, not a malformed value: its
    // own families are read, the launch's are not.
    {7, "7=socks5,v6:2001:db8::1", true, false},
    {7, "7=socks5,v6:2001:db8::1", false, false},
    {7, "7=http,v4", false, true},
    {7, "7=http,v4", true, true},
    {8, "7=socks5,name,address,v6:2001:db8::1", true, true},
    {8, "7=socks5,name,address,v6:2001:db8::1", false, false},
    {7, "7=socks5,name,address,v4,v6:2001:db8::1;8=socks5,name,address,v6:2001:db8::1", false, true},
    {8, "7=socks5,name,address,v4,v6:2001:db8::1;8=socks5,name,address,v6:2001:db8::1", true, false},
    // The entry "*" is the proxy of the launch, no context's own: the launch's fact, whatever the star entry says, in both directions.
    {7, "*=socks5,name,address,v4,v6:2001:db8::1", false, false},
    {7, "*=socks5,name,address,v4,v6:2001:db8::1", true, true},
    {7, "*=socks5,name,address,v6:2001:db8::1", false, false},
    {7, "*=socks5,name,address,v6:2001:db8::1", true, true},
    {7, "*=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v6:2001:db8::1", true, false},
    {7, "*=socks5,name,address,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1", false, true},
    {7, "*=v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1", false, true},
    {8, "*=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v6:2001:db8::1", false, false},
    // The default context is "0" in the roads.
    {0, "0=socks5,name,address,v6:2001:db8::1", true, false},
    // A value with garbage in it is malformed and gives no road to any context:
    // the launch decides (a reader that skipped the garbage would answer from the
    // entry of 7). How severe the reader is is covered in TestStealthRoute.cpp,
    // AMalformedListGivesNoRoadToAnyContext.
    {7, "7=socks5,name,address,v4,v6:2001:db8::1;07=socks5,name,address,v6:2001:db8::1", false, false},
    {7, "7=socks5,name,address,v6:2001:db8::1;x=socks5,name,address,v4,v6:2001:db8::1", true, true},
    {7, "x=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1", false, false},
    {7, "7=socks5,name,address,v4,v6:2001:db8::1,x", false, false},
};

}  // namespace

TEST(StealthDeclaredNetwork, TheIPv4OfTheExitOfAContextIsTheProxysOrTheLaunchs)
{
  for (const Row& row : kRows4) {
    EXPECT_EQ(StealthExitHasIPv4ForTests(row.mContext, nsDependentCString(row.mRoads),
                                 row.mLaunchHasIPv6),
              row.mExpected)
        << "context " << row.mContext << " roads [" << row.mRoads
        << "] launch " << row.mLaunchHasIPv6;
  }
}

// The IPv4 of the launch's exit is a fact of its own: the value of STEALTHFOX_EXIT_HAS_NO_IPV4 is the only input
// (StealthLaunchHasIPv4From takes it, nullptr when the variable is absent), and the declared network of WebRTC, which says
// only what the interface list of WebRTC holds, is not. Red on the old code, which took the argument for a declaration of the
// network and parsed it: "1" is no declaration, so it answered true and the first assertion below failed.
TEST(StealthDeclaredNetwork, TheFactOfTheLaunchHasIPv4IsItsOwnVariableAndNotTheDeclaration)
{
  // The variable at "1" (exactly): the exit has no IPv4, whatever the declaration of the network holds. "v4=10.0.0.5;v6=1" is a
  // declaration the parser accepts with an IPv4 interface; it is not an input of the fact, and the fact of IPv6 reads it alone.
  EXPECT_FALSE(StealthLaunchHasIPv4From("1"));
#ifdef MOZ_WEBRTC
  EXPECT_TRUE(StealthLaunchHasIPv6From("v4=10.0.0.5;v6=1"));
  // The declaration of a house with IPv6 only ("v4=none") does not say the exit has no IPv4: only the variable does.
  EXPECT_TRUE(StealthLaunchHasIPv6From("v4=none;v6=1"));
#endif
  // Without the variable the exit has IPv4: a browser run by hand, or by a client that does not know the field, is a retail one.
  EXPECT_TRUE(StealthLaunchHasIPv4From(nullptr));
  // Only the one word "1" says it: an empty value, "0" and any other text are an exit with IPv4.
  EXPECT_TRUE(StealthLaunchHasIPv4From(""));
  EXPECT_TRUE(StealthLaunchHasIPv4From("0"));
  EXPECT_TRUE(StealthLaunchHasIPv4From("true"));
  EXPECT_TRUE(StealthLaunchHasIPv4From("11"));
  EXPECT_TRUE(StealthLaunchHasIPv4From(" 1"));
  EXPECT_TRUE(StealthLaunchHasIPv4From("v4=none;v6=1"));
}

TEST(StealthDeclaredNetwork, TheContextHasIPv4IsReadFromTheRoadsPref)
{
  ContextLists restore;
  ASSERT_EQ(Preferences::SetCString(kRoads, "7=socks5,name,address,v4,v6:2001:db8::1;8=socks5,name,address,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_TRUE(StealthContextHasIPv4(7));
  EXPECT_FALSE(StealthContextHasIPv4(8));
  // A context with no proxy of its own goes out with the launch.
  EXPECT_EQ(StealthContextHasIPv4(3), StealthLaunchExitHasIPv4());
  // The entries without IPv4 are read per call.
  ASSERT_EQ(Preferences::SetCString(kRoads, "7=socks5,name,address,v6:2001:db8::1;8=socks5,name,address,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_FALSE(StealthContextHasIPv4(7));
  // An entry with no family is malformed: a malformed value gives no road to
  // any context, and the launch decides.
  ASSERT_EQ(Preferences::SetCString(kRoads, "7=socks5,name,address;8=socks5,name,address,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_EQ(StealthContextHasIPv4(7), StealthLaunchExitHasIPv4());
  EXPECT_EQ(StealthContextHasIPv6(7), StealthLaunchExitHasIPv6());
  ASSERT_EQ(Preferences::SetCString(kRoads, "7=socks5,name,address,v4;8=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_TRUE(StealthContextHasIPv4(7));
  EXPECT_FALSE(StealthContextHasIPv6(7));
  // With no roads at all the launch decides.
  ASSERT_EQ(Preferences::SetCString(kRoads, ""_ns), NS_OK);
  EXPECT_EQ(StealthContextHasIPv4(7), StealthLaunchExitHasIPv4());
}

TEST(StealthDeclaredNetwork, OnlyAnIdIsAContextsOwnProxy)
{
  // Whether a context has an entry of its own, or the browser's holds, is
  // the out-parameter of StealthRoadFrom.
  auto isOwn = [](uint32_t aId, const nsACString& aRoads, bool aExpectARoad) {
    bool own = true;
    const mozilla::Maybe<StealthRoad> road = StealthRoadFrom(aRoads, aId, &own);
    EXPECT_EQ(road.isSome(), aExpectARoad)
        << "[" << nsAutoCString(aRoads).get() << "] id " << aId;
    return own;
  };
  // The star is the proxy of the launch: it is no id.
  EXPECT_FALSE(isOwn(7, "*=socks5,name,address,v4,v6:2001:db8::1"_ns, true));
  EXPECT_FALSE(isOwn(0, "*=socks5,name,address,v4,v6:2001:db8::1"_ns, true));
  EXPECT_TRUE(isOwn(7, "*=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns, true));
  EXPECT_TRUE(isOwn(0, "0=socks5,name,address,v4,v6:2001:db8::1"_ns, true));
  // Keys that are no id (the old list had "x,07,7 8"): each one is a malformed
  // entry, so no context has a road, its own or the browser's.
  EXPECT_FALSE(isOwn(7, "x=socks5,name,address,v4,v6:2001:db8::1"_ns, false));
  EXPECT_FALSE(isOwn(7, "07=socks5,name,address,v4,v6:2001:db8::1"_ns, false));
  EXPECT_FALSE(isOwn(7, "7 8=socks5,name,address,v4,v6:2001:db8::1"_ns, false));
  EXPECT_FALSE(isOwn(7, ""_ns, false));
}

TEST(StealthDeclaredNetwork, TheFactOfTheLaunchIsTheDeclarationsAndRetailWithout)
{
  // No declaration, or one that does not parse: a browser run by hand is a
  // retail one, which has IPv6 until the OS says otherwise.
  EXPECT_TRUE(StealthLaunchHasIPv6From(nullptr));
  EXPECT_TRUE(StealthLaunchHasIPv6From(""));
  EXPECT_TRUE(StealthLaunchHasIPv6From("no network"));
  EXPECT_TRUE(StealthLaunchHasIPv6From("v4=192.168.1.2;v6=2"));
#ifdef MOZ_WEBRTC
  // The one parser of the declared network (nr_stealth_network.h): the value of
  // v6 is the fact.
  EXPECT_FALSE(StealthLaunchHasIPv6From("v4=192.168.1.2;v6=0"));
  EXPECT_TRUE(StealthLaunchHasIPv6From("v4=192.168.1.2;v6=1"));
#endif
}

TEST(StealthDeclaredNetwork, TheContextIsReadFromTheRoadsPref)
{
  ContextLists restore;
  ASSERT_EQ(Preferences::SetCString(kRoads, "7=socks5,name,address,v4,v6:2001:db8::1;8=socks5,name,address,v4"_ns), NS_OK);
  // A proxied context whose exit has IPv6, and one whose exit has none: the
  // launch of the process does not enter.
  EXPECT_TRUE(StealthContextHasIPv6(7));
  EXPECT_FALSE(StealthContextHasIPv6(8));
  // A context with no proxy of its own goes out with the launch.
  EXPECT_EQ(StealthContextHasIPv6(3), StealthLaunchExitHasIPv6());
  // The roads are read per call: the proxy of 7 loses its IPv6.
  ASSERT_EQ(Preferences::SetCString(kRoads, "7=socks5,name,address,v4;8=socks5,name,address,v4"_ns), NS_OK);
  EXPECT_FALSE(StealthContextHasIPv6(7));
  // And with no roads at all the launch decides.
  ASSERT_EQ(Preferences::SetCString(kRoads, ""_ns), NS_OK);
  EXPECT_EQ(StealthContextHasIPv6(7), StealthLaunchExitHasIPv6());
}

// The IPv6 address of the exit of a context is the one its road carries: the road of its own proxy, and for every other context
// the entry "*". It is empty where the road has none (no IPv6, no entry, a malformed value), and it agrees with the family of the
// context's own proxy road (StealthContextHasIPv6) on every context that has one.
TEST(StealthDeclaredNetwork, TheIPv6AddressOfTheExitOfAContextIsTheOneItsRoadCarries)
{
  ContextLists restore;
  nsAutoCString address;
  ASSERT_EQ(Preferences::SetCString(kRoads, "*=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::7;8=socks5,name,address,v4"_ns), NS_OK);
  // A context with a proxy of its own has the address of its own road ...
  EXPECT_TRUE(StealthContextIPv6Of(7, address));
  EXPECT_TRUE(address.EqualsLiteral("2001:db8::7")) << address.get();
  EXPECT_TRUE(StealthContextHasIPv6(7));
  // ... and one whose own road has no IPv6 has none: the entry "*" is not its exit.
  EXPECT_FALSE(StealthContextIPv6Of(8, address));
  EXPECT_TRUE(address.IsEmpty());
  EXPECT_FALSE(StealthContextHasIPv6(8));
  // Any other context has the road of the browser.
  EXPECT_TRUE(StealthContextIPv6Of(3, address));
  EXPECT_TRUE(address.EqualsLiteral("2001:db8::1")) << address.get();

  // The entry of a context that is the direct line (no kind of proxy) is not a proxy road of its own: the browser's road answers.
  ASSERT_EQ(Preferences::SetCString(kRoads, "*=socks5,name,address,v4,v6:2001:db8::1;7=v4,v6:2001:db8::7"_ns), NS_OK);
  EXPECT_TRUE(StealthContextIPv6Of(7, address));
  EXPECT_TRUE(address.EqualsLiteral("2001:db8::1")) << address.get();

  // No address where the road has none: the family of the launch is no address, and an address is never made up.
  ASSERT_EQ(Preferences::SetCString(kRoads, "*=socks5,name,address,v4"_ns), NS_OK);
  EXPECT_FALSE(StealthContextIPv6Of(3, address));
  EXPECT_TRUE(address.IsEmpty());
  ASSERT_EQ(Preferences::SetCString(kRoads, ""_ns), NS_OK);
  EXPECT_FALSE(StealthContextIPv6Of(3, address));
  // A malformed value (a bare v6) gives no road to any context.
  ASSERT_EQ(Preferences::SetCString(kRoads, "*=socks5,name,address,v4,v6;7=socks5,v4,v6:2001:db8::7"_ns), NS_OK);
  EXPECT_FALSE(StealthContextIPv6Of(7, address));
  EXPECT_FALSE(StealthContextIPv6Of(3, address));
  // The address is kept in its canonical text, however the writer spelled it.
  ASSERT_EQ(Preferences::SetCString(kRoads, "7=socks5,v4,v6:2001:0DB8:0:0:0:0:0:2"_ns), NS_OK);
  EXPECT_TRUE(StealthContextIPv6Of(7, address));
  EXPECT_TRUE(address.EqualsLiteral("2001:db8::2")) << address.get();
}

namespace mozilla::net {
namespace {

// An HttpConnectionBase with the connection info of the test and nothing else:
// the hook reads only that.
class FakeHttpConnection final : public HttpConnectionBase {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS

  explicit FakeHttpConnection(nsHttpConnectionInfo* aInfo) { mConnInfo = aInfo; }

  [[nodiscard]] nsresult Activate(nsAHttpTransaction*, uint32_t,
                                  int32_t) override {
    return NS_OK;
  }
  void Close(nsresult, bool) override {}
  bool CanReuse() override { return false; }
  bool CanDirectlyActivate() override { return false; }
  void DontReuse() override {}
  nsAHttpTransaction* Transaction() override { return nullptr; }
  void CloseTransaction(nsAHttpTransaction*, nsresult, bool) override {}
  [[nodiscard]] nsresult OnHeadersAvailable(nsAHttpTransaction*,
                                            nsHttpRequestHead*,
                                            nsHttpResponseHead*,
                                            bool*) override {
    return NS_OK;
  }
  [[nodiscard]] nsresult TakeTransport(nsISocketTransport**,
                                       nsIAsyncInputStream**,
                                       nsIAsyncOutputStream**) override {
    return NS_ERROR_NOT_IMPLEMENTED;
  }
  void PrintDiagnostics(nsCString&) override {}
  bool TestJoinConnection(const nsACString&, int32_t) override { return false; }
  bool JoinConnection(const nsACString&, int32_t) override { return false; }
  void GetTLSSocketControl(nsITLSSocketControl** aResult) override {
    *aResult = nullptr;
  }
  [[nodiscard]] nsresult ResumeSend() override { return NS_OK; }
  [[nodiscard]] nsresult ResumeRecv() override { return NS_OK; }
  [[nodiscard]] nsresult ForceSend() override { return NS_OK; }
  [[nodiscard]] nsresult ForceRecv() override { return NS_OK; }
  HttpVersion Version() override { return HttpVersion::v3_0; }
  bool LastTransactionExpectedNoContent() override { return false; }
  void SetLastTransactionExpectedNoContent(bool) override {}
  int64_t BytesWritten() override { return 0; }
  bool IsPersistent() override { return true; }
  bool IsReused() override { return false; }
  [[nodiscard]] nsresult PushBack(const char*, uint32_t) override {
    return NS_ERROR_NOT_IMPLEMENTED;
  }
  void SetEvent(nsresult) override {}
  nsresult GetSelfAddr(NetAddr* aAddr) override {
    *aAddr = NetAddr();
    return NS_OK;
  }
  nsresult GetPeerAddr(NetAddr* aAddr) override {
    *aAddr = NetAddr();
    return NS_OK;
  }
  bool ResolvedByTRR() override { return false; }
  nsIRequest::TRRMode EffectiveTRRMode() override {
    return nsIRequest::TRR_DEFAULT_MODE;
  }
  TRRSkippedReason TRRSkipReason() override {
    return nsITRRSkipReason::TRR_UNSET;
  }
  bool GetEchConfigUsed() override { return false; }
  PRIntervalTime LastWriteTime() override { return 0; }
  [[nodiscard]] nsresult CreateTunnelStream(nsAHttpTransaction*,
                                            HttpConnectionBase**,
                                            bool) override {
    return NS_ERROR_NOT_IMPLEMENTED;
  }

 private:
  ~FakeHttpConnection() = default;
};

NS_IMPL_ISUPPORTS(FakeHttpConnection, nsISupportsWeakReference)

// A connection of the user context 7 to an origin, through the proxy given
// (SOCKS5, or MASQUE: an HTTP/3 proxy; nullptr: no proxy), as the proxy service
// makes the proxy info.
already_AddRefed<HttpConnectionBase> MakeConnection(const char* aProxyType) {
  RefPtr<nsProxyInfo> proxy;
  if (aProxyType) {
    nsCOMPtr<nsIProtocolProxyService> ps =
        do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
    nsCOMPtr<nsIProxyInfo> info;
    nsresult rv = NS_ERROR_FAILURE;
    if (ps && "masque"_ns.Equals(aProxyType)) {
      rv = ps->NewMASQUEProxyInfo("gw.test"_ns, 8443,
                                  "https://gw.test:8443/.well-known/masque/udp/{target_host}/{target_port}/"_ns,
                                  ""_ns, ""_ns, 0, UINT32_MAX, nullptr,
                                  getter_AddRefs(info));
    } else if (ps) {
      rv = ps->NewProxyInfoWithAuth(nsDependentCString(aProxyType),
                                    "gw.test"_ns, 1080, ""_ns, ""_ns, ""_ns,
                                    ""_ns, 0, UINT32_MAX, nullptr,
                                    getter_AddRefs(info));
    }
    if (NS_FAILED(rv) || !info) {
      return nullptr;
    }
    proxy = static_cast<nsProxyInfo*>(info.get());
  }
  OriginAttributes attrs;
  attrs.mUserContextId = 7;
  RefPtr<nsHttpConnectionInfo> ci = new nsHttpConnectionInfo(
      "origin.test"_ns, 443, ""_ns, ""_ns, proxy, attrs, true, true);
  return do_AddRef(new FakeHttpConnection(ci));
}

NetAddr PeerAt(const char* aText) {
  NetAddr addr;
  EXPECT_TRUE(NS_SUCCEEDED(addr.InitFromString(nsDependentCString(aText), 443)))
      << aText;
  return addr;
}

// A DNS record that holds the addresses of the test, in order, and gives them as
// nsDNSRecord does (a port-less address in the array, the port set by
// GetNextAddr, NS_ERROR_NOT_AVAILABLE when it has no more). Its other methods
// are those of SingleDNSAddrRecord (ConnectionEstablisher.cpp).
class FakeAddrRecord final : public nsIDNSAddrRecord {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSIDNSRECORD
  NS_DECL_NSIDNSADDRRECORD

  explicit FakeAddrRecord(std::initializer_list<const char*> aTexts) {
    for (const char* text : aTexts) {
      NetAddr addr;
      EXPECT_TRUE(NS_SUCCEEDED(addr.InitFromString(nsDependentCString(text), 0)))
          << text;
      mAddrs.AppendElement(addr);
    }
  }

 private:
  ~FakeAddrRecord() = default;

  nsTArray<NetAddr> mAddrs;
  size_t mIndex = 0;
};

NS_IMPL_ISUPPORTS(FakeAddrRecord, nsIDNSRecord, nsIDNSAddrRecord)

NS_IMETHODIMP
FakeAddrRecord::GetCanonicalName(nsACString& aResult) {
  aResult.Truncate();
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::IsTRR(bool* aRetval) {
  *aRetval = false;
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::ResolvedInSocketProcess(bool* aRetval) {
  *aRetval = false;
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::GetTrrFetchDuration(double* aTime) {
  *aTime = 0.0;
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::GetTrrFetchDurationNetworkOnly(double* aTime) {
  *aTime = 0.0;
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::GetScriptableNextAddr(uint16_t aPort, nsINetAddr** aResult) {
  return NS_ERROR_NOT_IMPLEMENTED;
}

NS_IMETHODIMP
FakeAddrRecord::GetNextAddrAsString(nsACString& aResult) {
  return NS_ERROR_NOT_IMPLEMENTED;
}

NS_IMETHODIMP
FakeAddrRecord::HasMore(bool* aResult) {
  *aResult = mIndex < mAddrs.Length();
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::Rewind() {
  mIndex = 0;
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::ReportUnusable(uint16_t aPort) {
  return NS_ERROR_NOT_IMPLEMENTED;
}

NS_IMETHODIMP
FakeAddrRecord::GetEffectiveTRRMode(nsIRequest::TRRMode* aMode) {
  *aMode = nsIRequest::TRR_DEFAULT_MODE;
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::GetTrrSkipReason(nsITRRSkipReason::value* aReason) {
  *aReason = nsITRRSkipReason::TRR_UNSET;
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::GetTtl(uint32_t* aTtl) {
  *aTtl = 60;
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::GetLastUpdate(mozilla::TimeStamp* aLastUpdate) {
  *aLastUpdate = mozilla::TimeStamp::Now();
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::GetFromStaleCache(bool* aResult) {
  *aResult = false;
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::GetNextAddr(uint16_t aPort, NetAddr* aAddr) {
  if (mIndex >= mAddrs.Length()) {
    return NS_ERROR_NOT_AVAILABLE;
  }
  *aAddr = mAddrs[mIndex++];
  uint16_t port = htons(aPort);
  if (aAddr->raw.family == AF_INET) {
    aAddr->inet.port = port;
  } else if (aAddr->raw.family == AF_INET6) {
    aAddr->inet6.port = port;
  }
  return NS_OK;
}

NS_IMETHODIMP
FakeAddrRecord::GetAddresses(nsTArray<NetAddr>& aAddressArray) {
  aAddressArray = mAddrs.Clone();
  return NS_OK;
}

// The text of an address, as the CONNECT writes it into its target.
nsCString TextOf(const NetAddr& aAddr) {
  char buf[kIPv6CStrBufSize];
  EXPECT_TRUE(aAddr.ToStringBuffer(buf, sizeof(buf)));
  return nsCString(buf);
}

uint16_t PortOf(const NetAddr& aAddr) {
  uint16_t port = 0;
  EXPECT_TRUE(NS_SUCCEEDED(aAddr.GetPort(&port)));
  return port;
}

}  // namespace

// The hook of HttpConnectionUDP::InitCommon. The context 7 has a proxy of its
// own; whether its exit has IPv6 is the token v6 of its entry in network.trr.stealth.roads. A connection behind a
// SOCKS5 proxy is refused when the exit has none, as a direct one is. The peer
// of a connection to an HTTP/3 proxy (MASQUE) is the proxy itself
// (HttpConnectionUDP::Init takes the port of the proxy), not the destination
// behind it, and it is not refused.
TEST(StealthDeclaredNetwork, AnHttp3PeerBehindASocksProxyIsUnreachableWhenTheExitHasNoIPv6)
{
  ContextLists restore;
  ASSERT_EQ(Preferences::SetCString(::kRoads, "7=socks5,name,address,v4"_ns), NS_OK);
  ASSERT_FALSE(StealthContextHasIPv6(7));

  RefPtr<HttpConnectionBase> socks = MakeConnection("socks");
  ASSERT_TRUE(socks);
  ASSERT_TRUE(socks->ConnectionInfo()->UsingProxy());
  ASSERT_FALSE(socks->ConnectionInfo()->IsHttp3ProxyConnection());
  RefPtr<HttpConnectionBase> direct = MakeConnection(nullptr);
  ASSERT_TRUE(direct);
  ASSERT_FALSE(direct->ConnectionInfo()->UsingProxy());
  RefPtr<HttpConnectionBase> masque = MakeConnection("masque");
  ASSERT_TRUE(masque);
  ASSERT_TRUE(masque->ConnectionInfo()->IsHttp3ProxyConnection());
  NetAddr v6 = PeerAt("2606:4700:4700::1111");
  NetAddr v4 = PeerAt("192.0.2.4");

  EXPECT_TRUE(StealthUdpPeerRefused(socks, v6, false));
  // The control that was the rule: a direct connection answers the same.
  EXPECT_TRUE(StealthUdpPeerRefused(direct, v6, false));
  // The peer of a connection to an HTTP/3 proxy is the proxy: not refused.
  EXPECT_FALSE(StealthUdpPeerRefused(masque, v6, false));
  // Inside a tunnel the peer is the tunnel's: not refused.
  EXPECT_FALSE(StealthUdpPeerRefused(socks, v6, true));
  // An IPv4 peer is not a question of the exit.
  EXPECT_FALSE(StealthUdpPeerRefused(socks, v4, false));
  // A class the TCP rule answers with something else than "no route".
  EXPECT_FALSE(StealthUdpPeerRefused(socks, PeerAt("fe80::1"), false));

  // The exit of the context has IPv6 (its entry has the token v6):
  // nothing is refused.
  ASSERT_EQ(Preferences::SetCString(::kRoads, "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  ASSERT_TRUE(StealthContextHasIPv6(7));
  EXPECT_FALSE(StealthUdpPeerRefused(socks, v6, false));
  EXPECT_FALSE(StealthUdpPeerRefused(direct, v6, false));
}

// The one rule of the address a connection takes from a record: the CONNECT of a
// tunnel takes it from StealthNextAddrOfTheExit.
// The retail connects to the first address its host can reach, in the order of
// the record: a host with no IPv6 route reaches no IPv6 address, so it takes the
// first IPv4 address; a name with only AAAA records is refused there, and a name
// with no address does not resolve.
TEST(StealthDeclaredNetwork, TheAddressAConnectionTakesIsTheFirstOfTheRecordOfAFamilyTheExitHas)
{
  NetAddr v4 = PeerAt("203.0.113.7");
  NetAddr v6 = PeerAt("2001:db8::7");
  // The family a host can reach: IPv4 always, IPv6 only where the exit has it.
  EXPECT_TRUE(StealthExitHasFamilyOf(v4, true, true));
  EXPECT_TRUE(StealthExitHasFamilyOf(v4, true, false));
  EXPECT_TRUE(StealthExitHasFamilyOf(v6, true, true));
  EXPECT_FALSE(StealthExitHasFamilyOf(v6, true, false));

  NetAddr got;
  // IPv6 first in the record, an exit with no IPv6: the first IPv4 address, with
  // the port asked for.
  {
    RefPtr<FakeAddrRecord> record =
        new FakeAddrRecord({"2001:db8::7", "203.0.113.7"});
    ASSERT_EQ(StealthNextAddrOfTheExit(record, 443, true, false, &got), NS_OK);
    EXPECT_EQ(got.raw.family, AF_INET);
    EXPECT_STREQ(TextOf(got).get(), "203.0.113.7");
    EXPECT_EQ(PortOf(got), 443);
  }
  // The same record through an exit with IPv6: the first address, as it is.
  {
    RefPtr<FakeAddrRecord> record =
        new FakeAddrRecord({"2001:db8::7", "203.0.113.7"});
    ASSERT_EQ(StealthNextAddrOfTheExit(record, 443, true, true, &got), NS_OK);
    EXPECT_EQ(got.raw.family, AF_INET6);
    EXPECT_STREQ(TextOf(got).get(), "2001:db8::7");
    EXPECT_EQ(PortOf(got), 443);
  }
  // IPv4 first: the first address, whatever the exit has.
  {
    RefPtr<FakeAddrRecord> record =
        new FakeAddrRecord({"203.0.113.8", "2001:db8::8"});
    ASSERT_EQ(StealthNextAddrOfTheExit(record, 443, true, false, &got), NS_OK);
    EXPECT_STREQ(TextOf(got).get(), "203.0.113.8");
  }
  // Only IPv6 in the record: an exit with no IPv6 refuses it (the retail host
  // has no route to it), an exit with IPv6 takes it.
  {
    RefPtr<FakeAddrRecord> record = new FakeAddrRecord({"2001:db8::9"});
    EXPECT_EQ(StealthNextAddrOfTheExit(record, 443, true, false, &got),
              NS_ERROR_CONNECTION_REFUSED);
  }
  {
    RefPtr<FakeAddrRecord> record = new FakeAddrRecord({"2001:db8::9"});
    ASSERT_EQ(StealthNextAddrOfTheExit(record, 443, true, true, &got), NS_OK);
    EXPECT_STREQ(TextOf(got).get(), "2001:db8::9");
  }
  // A record with no address is no refusal: the name does not resolve.
  {
    RefPtr<FakeAddrRecord> record =
        new FakeAddrRecord(std::initializer_list<const char*>{});
    nsresult rv = StealthNextAddrOfTheExit(record, 443, true, false, &got);
    EXPECT_TRUE(NS_FAILED(rv));
    EXPECT_NE(rv, NS_ERROR_CONNECTION_REFUSED);
  }
}

// The helper of the tests of the order of a record: an AddrInfo of the TRR
// type with the addresses given, as TRR.cpp builds the one of an HTTPS record.
static already_AddRefed<AddrInfo> MakeAddrInfo(
    std::initializer_list<const char*> aTexts) {
  nsTArray<NetAddr> addresses;
  for (const char* text : aTexts) {
    NetAddr addr;
    EXPECT_TRUE(NS_SUCCEEDED(addr.InitFromString(nsDependentCString(text), 0)))
        << text;
    addresses.AppendElement(addr);
  }
  return do_AddRef(new AddrInfo("h3hint.test"_ns, DNSResolverType::TRR,
                                TRRTYPE_A, std::move(addresses), 60));
}

// The texts of the addresses of a record, in its order.
static nsTArray<nsCString> TextsOf(AddrInfo* aInfo) {
  nsTArray<nsCString> texts;
  for (const NetAddr& addr : aInfo->Addresses()) {
    texts.AppendElement(TextOf(addr));
  }
  return texts;
}

static bool TextsAre(AddrInfo* aInfo,
                     std::initializer_list<const char*> aExpected) {
  nsTArray<nsCString> texts = TextsOf(aInfo);
  if (texts.Length() != aExpected.size()) {
    return false;
  }
  size_t i = 0;
  for (const char* expected : aExpected) {
    if (!texts[i++].EqualsASCII(expected)) {
      return false;
    }
  }
  return true;
}

// The rule of the order, pure: a stable partition, the addresses of the family
// the exit has first and each family in the order it came in.
TEST(StealthDeclaredNetwork, TheExitFamilyFirstIsAStablePartition)
{
  NetAddr v6a = PeerAt("2001:db8::a");
  NetAddr v6b = PeerAt("2001:db8::b");
  NetAddr v4a = PeerAt("192.0.2.1");
  NetAddr v4b = PeerAt("192.0.2.2");
  auto listOf = [](std::initializer_list<NetAddr> aAddrs) {
    nsTArray<NetAddr> list;
    for (const NetAddr& addr : aAddrs) {
      list.AppendElement(addr);
    }
    return list;
  };

  // An exit with no IPv6: the IPv4 addresses first, each family in its order.
  {
    nsTArray<NetAddr> in = listOf({v6a, v4a, v6b, v4b});
    nsTArray<NetAddr> out;
    ASSERT_TRUE(StealthExitFamilyFirst(in, true, false, &out));
    ASSERT_EQ(out.Length(), 4u);
    EXPECT_TRUE(out[0] == v4a);
    EXPECT_TRUE(out[1] == v4b);
    EXPECT_TRUE(out[2] == v6a);
    EXPECT_TRUE(out[3] == v6b);
    // The input is not touched.
    ASSERT_EQ(in.Length(), 4u);
    EXPECT_TRUE(in[0] == v6a);
    EXPECT_TRUE(in[1] == v4a);
  }
  // An exit with IPv6 has the family of every address: the order stays.
  {
    nsTArray<NetAddr> in = listOf({v6a, v4a, v6b, v4b});
    nsTArray<NetAddr> out;
    out.AppendElement(v4a);
    EXPECT_FALSE(StealthExitFamilyFirst(in, true, true, &out));
    ASSERT_EQ(out.Length(), 1u) << "*aOut is left alone when the order stays";
    EXPECT_TRUE(out[0] == v4a);
  }
  // Already in the order: false.
  {
    nsTArray<NetAddr> in = listOf({v4a, v6a});
    nsTArray<NetAddr> out;
    EXPECT_FALSE(StealthExitFamilyFirst(in, true, false, &out));
    EXPECT_TRUE(out.IsEmpty());
  }
  // Only IPv6, only IPv4, and nothing: false.
  {
    nsTArray<NetAddr> out;
    EXPECT_FALSE(StealthExitFamilyFirst(listOf({v6a, v6b}), true, false, &out));
    EXPECT_FALSE(StealthExitFamilyFirst(listOf({v4a, v4b}), true, false, &out));
    EXPECT_FALSE(StealthExitFamilyFirst(listOf({}), true, false, &out));
    EXPECT_TRUE(out.IsEmpty());
  }
}

// The rule takes the pair of facts: an address is one the exit can reach when the exit has the family of the address. The IPv6 first
// for an exit with no IPv4 is the same stable partition, and an exit with neither family reaches nothing (the launch's parser and
// Juggler never make one, but the rule stays total).
TEST(StealthDeclaredNetwork, TheRuleOfTheFamilyTakesTheTwoFactsOfTheExit)
{
  NetAddr v4 = PeerAt("203.0.113.7");
  NetAddr v6 = PeerAt("2001:db8::7");
  EXPECT_TRUE(StealthExitHasFamilyOf(v4, true, true));
  EXPECT_TRUE(StealthExitHasFamilyOf(v6, true, true));
  EXPECT_TRUE(StealthExitHasFamilyOf(v4, true, false));
  EXPECT_FALSE(StealthExitHasFamilyOf(v6, true, false));
  EXPECT_FALSE(StealthExitHasFamilyOf(v4, false, true));
  EXPECT_TRUE(StealthExitHasFamilyOf(v6, false, true));
  EXPECT_FALSE(StealthExitHasFamilyOf(v4, false, false));
  EXPECT_FALSE(StealthExitHasFamilyOf(v6, false, false));

  NetAddr v6a = PeerAt("2001:db8::a");
  NetAddr v6b = PeerAt("2001:db8::b");
  NetAddr v4a = PeerAt("192.0.2.1");
  NetAddr v4b = PeerAt("192.0.2.2");
  auto listOf = [](std::initializer_list<NetAddr> aAddrs) {
    nsTArray<NetAddr> list;
    for (const NetAddr& addr : aAddrs) {
      list.AppendElement(addr);
    }
    return list;
  };
  // An exit with no IPv4: the IPv6 addresses first, each family in its order.
  {
    nsTArray<NetAddr> in = listOf({v4a, v6a, v4b, v6b});
    nsTArray<NetAddr> out;
    ASSERT_TRUE(StealthExitFamilyFirst(in, false, true, &out));
    ASSERT_EQ(out.Length(), 4u);
    EXPECT_TRUE(out[0] == v6a);
    EXPECT_TRUE(out[1] == v6b);
    EXPECT_TRUE(out[2] == v4a);
    EXPECT_TRUE(out[3] == v4b);
    ASSERT_EQ(in.Length(), 4u);
    EXPECT_TRUE(in[0] == v4a);
  }
  // Already in that order: false, and *aOut is left alone.
  {
    nsTArray<NetAddr> out;
    EXPECT_FALSE(StealthExitFamilyFirst(listOf({v6a, v4a}), false, true, &out));
    EXPECT_TRUE(out.IsEmpty());
  }
  // The exit with both families keeps every order.
  {
    nsTArray<NetAddr> out;
    EXPECT_FALSE(StealthExitFamilyFirst(listOf({v4a, v6a, v4b}), true, true, &out));
    EXPECT_TRUE(out.IsEmpty());
  }

  // The address a connection takes: an exit with no IPv4 takes the first IPv6 address of the record, and refuses a name that has only
  // A records, as a host with no IPv4 route does.
  NetAddr got;
  {
    RefPtr<FakeAddrRecord> record = new FakeAddrRecord({"203.0.113.7", "2001:db8::7"});
    ASSERT_EQ(StealthNextAddrOfTheExit(record, 443, false, true, &got), NS_OK);
    EXPECT_EQ(got.raw.family, AF_INET6);
    EXPECT_STREQ(TextOf(got).get(), "2001:db8::7");
    EXPECT_EQ(PortOf(got), 443);
  }
  {
    RefPtr<FakeAddrRecord> record = new FakeAddrRecord({"203.0.113.9"});
    EXPECT_EQ(StealthNextAddrOfTheExit(record, 443, false, true, &got), NS_ERROR_CONNECTION_REFUSED);
  }
  {
    RefPtr<FakeAddrRecord> record = new FakeAddrRecord({"203.0.113.9"});
    ASSERT_EQ(StealthNextAddrOfTheExit(record, 443, true, true, &got), NS_OK);
    EXPECT_STREQ(TextOf(got).get(), "203.0.113.9");
  }
}

// The lookup of the session on an exit with no IPv6 ends with the IPv4
// addresses first. The context 7 has a proxy of its own whose exit has none.
TEST(StealthDeclaredNetwork, ALookupOfTheSessionOnAnExitWithoutIPv6FinishesWithTheIPv4AddressesFirst)
{
  ContextLists restore;
  ASSERT_EQ(Preferences::SetCString(::kRoads, "7=socks5,name,address,v4"_ns), NS_OK);
  ASSERT_FALSE(StealthContextHasIPv6(7));

  RefPtr<AddrInfo> before = MakeAddrInfo({"2606:4700:4700::1111", "192.0.2.4"});
  RefPtr<AddrInfo> info = StealthSessionOrderOfTheExit(
      nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=7"_ns, before);
  ASSERT_TRUE(info);
  EXPECT_NE(info.get(), before.get()) << "a new AddrInfo, as preferIPv6 builds it";
  EXPECT_TRUE(TextsAre(info, {"192.0.2.4", "2606:4700:4700::1111"}));
  EXPECT_TRUE(info->Hostname().EqualsLiteral("h3hint.test"));
  EXPECT_TRUE(info->IsTRR());
  // The record that was replaced is as it was.
  EXPECT_TRUE(TextsAre(before, {"2606:4700:4700::1111", "192.0.2.4"}));

  // A record already in that order is left as it is.
  RefPtr<AddrInfo> ordered =
      MakeAddrInfo({"192.0.2.4", "2606:4700:4700::1111"});
  RefPtr<AddrInfo> orderedAfter = StealthSessionOrderOfTheExit(
      nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=7"_ns, ordered);
  EXPECT_EQ(orderedAfter.get(), ordered.get());

  // A record that is gone, and one of a single address, are left as they are.
  RefPtr<AddrInfo> noneAfter = StealthSessionOrderOfTheExit(
      nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=7"_ns, nullptr);
  EXPECT_FALSE(noneAfter);
  RefPtr<AddrInfo> one = MakeAddrInfo({"2606:4700:4700::1111"});
  RefPtr<AddrInfo> oneAfter = StealthSessionOrderOfTheExit(
      nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=7"_ns, one);
  EXPECT_EQ(oneAfter.get(), one.get());
}

// On an exit with IPv6 the record is the one the DoH merged.
TEST(StealthDeclaredNetwork, OnAnExitWithIPv6TheOrderOfTheRecordStays)
{
  ContextLists restore;
  ASSERT_EQ(Preferences::SetCString(::kRoads, "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  ASSERT_TRUE(StealthContextHasIPv6(7));

  RefPtr<AddrInfo> before = MakeAddrInfo({"2606:4700:4700::1111", "192.0.2.4"});
  RefPtr<AddrInfo> info = StealthSessionOrderOfTheExit(
      nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=7"_ns, before);
  EXPECT_EQ(info.get(), before.get());
  EXPECT_TRUE(TextsAre(info, {"2606:4700:4700::1111", "192.0.2.4"}));
}

// What is the session's lookup, and the lookups that are not.
TEST(StealthDeclaredNetwork, ALookupThatIsNotTheSessionsKeepsItsOrder)
{
  ContextLists restore;
  ASSERT_EQ(Preferences::SetCString(::kRoads, "7=socks5,name,address,v4"_ns), NS_OK);
  ASSERT_FALSE(StealthContextHasIPv6(7));

  auto keeps = [](nsIRequest::TRRMode aMode, const nsACString& aServer,
                  const nsACString& aSuffix) {
    RefPtr<AddrInfo> before =
        MakeAddrInfo({"2606:4700:4700::1111", "192.0.2.4"});
    RefPtr<AddrInfo> info =
        StealthSessionOrderOfTheExit(aMode, aServer, aSuffix, before);
    return info.get() == before.get() &&
           TextsAre(info, {"2606:4700:4700::1111", "192.0.2.4"});
  };
  // The control: the session's lookup of the context 7 is ordered.
  EXPECT_FALSE(keeps(nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=7"_ns));
  // (a) A context with no entry of its own has no proxy.
  EXPECT_TRUE(keeps(nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=8"_ns));
  // (b) A TRR server of its own is not the session's.
  EXPECT_TRUE(keeps(nsIRequest::TRR_ONLY_MODE, "https://doh.example/dns-query"_ns,
                    "^userContextId=7"_ns));
  // (c) A lookup that is not TRR_ONLY is not the session's.
  EXPECT_TRUE(keeps(nsIRequest::TRR_DISABLED_MODE, ""_ns,
                    "^userContextId=7"_ns));

  // The table of the context of a lookup.
  auto contextOf = [](nsIRequest::TRRMode aMode, const nsACString& aServer,
                      const nsACString& aSuffix) {
    return StealthSessionContextOfLookup(aMode, aServer, aSuffix);
  };
  Maybe<uint32_t> session =
      contextOf(nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=7"_ns);
  ASSERT_TRUE(session.isSome());
  EXPECT_EQ(*session, 7u);
  EXPECT_TRUE(contextOf(nsIRequest::TRR_ONLY_MODE, ""_ns,
                        "^userContextId=8"_ns).isNothing());
  EXPECT_TRUE(contextOf(nsIRequest::TRR_ONLY_MODE,
                        "https://doh.example/dns-query"_ns,
                        "^userContextId=7"_ns).isNothing());
  EXPECT_TRUE(contextOf(nsIRequest::TRR_DISABLED_MODE, ""_ns,
                        "^userContextId=7"_ns).isNothing());
  EXPECT_TRUE(contextOf(nsIRequest::TRR_DEFAULT_MODE, ""_ns,
                        "^userContextId=7"_ns).isNothing());
  // The default context has the id 0: the session's when the roads have an
  // entry "0" or "*", and not when they have neither.
  EXPECT_TRUE(contextOf(nsIRequest::TRR_ONLY_MODE, ""_ns, ""_ns).isNothing());
  ASSERT_EQ(Preferences::SetCString(::kRoads, "0=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  Maybe<uint32_t> byZero = contextOf(nsIRequest::TRR_ONLY_MODE, ""_ns, ""_ns);
  ASSERT_TRUE(byZero.isSome());
  EXPECT_EQ(*byZero, 0u);
  ASSERT_EQ(Preferences::SetCString(::kRoads, "*=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  Maybe<uint32_t> byStar = contextOf(nsIRequest::TRR_ONLY_MODE, ""_ns, ""_ns);
  ASSERT_TRUE(byStar.isSome());
  EXPECT_EQ(*byStar, 0u);
  // The star is every context, with its own id.
  Maybe<uint32_t> byStarOf8 =
      contextOf(nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=8"_ns);
  ASSERT_TRUE(byStarOf8.isSome());
  EXPECT_EQ(*byStarOf8, 8u);
}

// A record with only IPv6 addresses has no IPv4 address to put first: its order
// stays, and the UDP socket of HTTP/3 refuses the first address, as the OS of a
// host with no IPv6 route does.
TEST(StealthDeclaredNetwork, ARecordOfOnlyIPv6AddressesKeepsItsOrderAndTheUdpSocketRefusesItsFirstAddress)
{
  ContextLists restore;
  ASSERT_EQ(Preferences::SetCString(::kRoads, "7=socks5,name,address,v4"_ns), NS_OK);
  ASSERT_FALSE(StealthContextHasIPv6(7));

  RefPtr<AddrInfo> before = MakeAddrInfo({"2001:db8::9", "2001:db8::a"});
  RefPtr<AddrInfo> info = StealthSessionOrderOfTheExit(
      nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=7"_ns, before);
  EXPECT_EQ(info.get(), before.get());
  EXPECT_TRUE(TextsAre(info, {"2001:db8::9", "2001:db8::a"}));

  // What InitCommon does with the first address, with the port.
  NetAddr peer = PeerAt("2001:db8::9");
  EXPECT_EQ(PortOf(peer), 443);
  RefPtr<HttpConnectionBase> socks = MakeConnection("socks");
  ASSERT_TRUE(socks);
  EXPECT_TRUE(StealthUdpPeerRefused(socks, peer, false));
}

}  // namespace mozilla::net
