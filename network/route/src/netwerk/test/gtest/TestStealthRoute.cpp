/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The one rule of how a destination is reached through a road: the reading of
// the registry of the roads (with the kind of the proxy of each entry) and the
// rule itself. All of it is pure, so the tests are tables: no pref, no
// service, no wait, no thread. Each test carries its own negative control: the
// same input with one fact flipped, and the other outcome asserted in the same
// test.

#include "../../base/StealthRoute.h"

#include <initializer_list>
#include <iterator>

#include "gtest/gtest.h"
#include "mozilla/Maybe.h"
#include "mozilla/Preferences.h"
#include "nsString.h"

using namespace mozilla::net;

namespace {

// The registry of the roads (network.trr.stealth.roads) for the length of a
// test, given back as it was. Only the tests of StealthRoadOf use it: the rest
// of this file is pure.
class StealthTestRoadsGuard {
 public:
  explicit StealthTestRoadsGuard(const char* aValue) {
    mHad = NS_SUCCEEDED(mozilla::Preferences::GetCString(kPref, mOld));
    EXPECT_EQ(
        mozilla::Preferences::SetCString(kPref, nsDependentCString(aValue)),
        NS_OK);
  }
  ~StealthTestRoadsGuard() {
    if (mHad) {
      mozilla::Preferences::SetCString(kPref, mOld);
    } else {
      mozilla::Preferences::ClearUser(kPref);
    }
  }

 private:
  static constexpr const char* kPref = "network.trr.stealth.roads";
  nsAutoCString mOld;
  bool mHad = false;
};

StealthRoad StealthTestRoad(bool aName, bool aAddress, bool aV4,
                            bool aV6) {
  StealthRoad road;
  road.mName = aName;
  road.mAddress = aAddress;
  road.mV4 = aV4;
  road.mV6 = aV6;
  return road;
}

// A proxy that accepts every form, and an exit with both families.
StealthRoad StealthTestFullRoad() {
  return StealthTestRoad(true, true, true, true);
}

// A proxy that accepts only names with an IPv4 exit.
StealthRoad StealthTestNamesRoad() {
  return StealthTestRoad(true, false, true, false);
}

// The kind of the proxy is a field of the road: the road with the kind given.
StealthRoute StealthTestRouteOf(StealthRouteProxy aProxy,
                                const StealthRoad& aRoad,
                                StealthRouteDestination aDestination) {
  StealthRoad road = aRoad;
  road.mProxy = aProxy;
  return StealthRouteFor(road, aDestination);
}

mozilla::Maybe<StealthRoad> StealthTestRoadOf(const char* aRoads,
                                              uint32_t aId) {
  return StealthRoadFrom(nsDependentCString(aRoads), aId);
}

// Whether the value is malformed for the id, as StealthRoadFrom tells it apart
// from the empty value and from a value with no entry for the id. The out
// parameter starts true, so a reader that leaves it alone is seen.
bool StealthTestIsMalformed(const char* aRoads, uint32_t aId) {
  bool malformed = true;
  StealthRoadFrom(nsDependentCString(aRoads), aId, nullptr, &malformed);
  return malformed;
}

constexpr StealthRouteProxy kStealthTestTunnelProxies[] = {
    StealthRouteProxy::kSocks5, StealthRouteProxy::kHttp};

constexpr StealthRouteDestination kStealthTestDestinations[] = {
    StealthRouteDestination::kName, StealthRouteDestination::kAddress,
    StealthRouteDestination::kTheDoHServer};

}  // namespace

TEST(StealthRoute, TheRoadOfAContextIsItsOwnEntryElseTheBrowserWideOne)
{
  const char* roads =
      "*=name,v4;5=address,v6:2001:db8::1;0=name,address,v4,v6:2001:db8::1;"
      "4294967295=v4,address";

  // The own entry wins, and it is not merged with the browser-wide one: the
  // browser-wide road accepts a name and has IPv4, the own one neither.
  mozilla::Maybe<StealthRoad> own = StealthTestRoadOf(roads, 5);
  ASSERT_TRUE(own.isSome());
  EXPECT_FALSE(own->mName);
  EXPECT_TRUE(own->mAddress);
  EXPECT_FALSE(own->mV4);
  EXPECT_TRUE(own->mV6);

  // Another id falls back to the entry "*".
  mozilla::Maybe<StealthRoad> other = StealthTestRoadOf(roads, 6);
  ASSERT_TRUE(other.isSome());
  EXPECT_TRUE(other->mName);
  EXPECT_FALSE(other->mAddress);
  EXPECT_TRUE(other->mV4);
  EXPECT_FALSE(other->mV6);

  // The ends of the range of an id work, and the order of the tokens does not
  // matter.
  mozilla::Maybe<StealthRoad> zero = StealthTestRoadOf(roads, 0);
  ASSERT_TRUE(zero.isSome());
  EXPECT_TRUE(zero->mName && zero->mAddress && zero->mV4 &&
              zero->mV6);
  mozilla::Maybe<StealthRoad> last = StealthTestRoadOf(roads, 4294967295u);
  ASSERT_TRUE(last.isSome());
  EXPECT_FALSE(last->mName);
  EXPECT_TRUE(last->mAddress);
  EXPECT_TRUE(last->mV4);

  // Without an entry "*" and without an own entry there is no road; the control
  // is the same value with an entry "*" added, which gives the other id one.
  EXPECT_TRUE(StealthTestRoadOf("5=name,v4", 5).isSome());
  EXPECT_TRUE(StealthTestRoadOf("5=name,v4", 6).isNothing());
  EXPECT_TRUE(StealthTestRoadOf("5=name,v4;*=address,v6:2001:db8::1", 6).isSome());
}

TEST(StealthRoute, AMalformedListGivesNoRoadToAnyContext)
{
  struct Case {
    const char* mMalformed;
    // The same value with the one fault mended.
    const char* mMended;
    uint32_t mMendedId;
  };
  const Case cases[] = {
      // An entry with no "=".
      {"1;2=name,v4", "1=name,v4;2=name,v4", 1},
      // A key that is not an id.
      {"=name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"-1=name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"+1=name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"01=name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"4294967296=name,v4;2=name,v4", "4294967295=name,v4;2=name,v4",
       4294967295u},
      {"99999999999=name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1x=name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"**=name,v4;2=name,v4", "*=name,v4;2=name,v4", 7},
      {"x=name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"*6=name,v4;2=name,v4", "*=name,v4;2=name,v4", 7},
      {"6.0=name,v4;2=name,v4", "60=name,v4;2=name,v4", 60},
      {"0x6=name,v4;2=name,v4", "6=name,v4;2=name,v4", 6},
      // A key with an inner space.
      {"7 8=name,v4;2=name,v4", "78=name,v4;2=name,v4", 78},
      // A key with leading zeros: "0" itself is an id, "00" and "007" are not.
      {"00=name,v4;2=name,v4", "0=name,v4;2=name,v4", 0},
      {"007=name,v4;2=name,v4", "7=name,v4;2=name,v4", 7},
      // A token that is not a known word.
      {"1=name,v4,bogus;2=name,v4", "1=name,v4,address;2=name,v4", 1},
      {"1=Name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=Socks5,name,v4;2=name,v4", "1=socks5,name,v4;2=name,v4", 1},
      {"1=socks,name,v4;2=name,v4", "1=socks5,name,v4;2=name,v4", 1},
      {"1=https,name,v4;2=name,v4", "1=http,name,v4;2=name,v4", 1},
      // A token twice.
      {"1=name,name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      // A key twice, the browser-wide one too.
      {"1=name,v4;1=address,v6:2001:db8::1;2=name,v4", "1=name,v4;3=address,v6:2001:db8::1;2=name,v4",
       1},
      {"*=name,v4;*=address,v6:2001:db8::1;2=name,v4", "*=name,v4;3=address,v6:2001:db8::1;2=name,v4",
       7},
      // An exit with no family.
      {"1=name;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=socks5,name;2=name,v4", "1=socks5,name,v4;2=name,v4", 1},
      {"1=address;2=name,v4", "1=address,v4;2=name,v4", 1},
      // Two kinds of proxy in one entry, the same twice or two different.
      {"1=socks5,socks5,name,v4;2=name,v4", "1=socks5,name,v4;2=name,v4", 1},
      {"1=http,socks5,name,v4;2=name,v4", "1=http,name,v4;2=name,v4", 1},
      {"1=name,socks4,v4,http;2=name,v4", "1=name,socks4,v4;2=name,v4", 1},
      // A space, anywhere.
      {" 1=name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1 =name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1= name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=name, v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=name,v4 ;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=name,v4; 2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=name,v4;2=name,v4 ", "1=name,v4;2=name,v4", 1},
      // An empty entry: a leading, a trailing, a doubled ";".
      {";1=name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=name,v4;2=name,v4;", "1=name,v4;2=name,v4", 1},
      {"1=name,v4;;2=name,v4", "1=name,v4;2=name,v4", 1},
      // An empty token.
      {"1=name,,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=name,v4,;2=name,v4", "1=name,v4;2=name,v4", 1},
      {"1=,name,v4;2=name,v4", "1=name,v4;2=name,v4", 1},
  };
  for (const Case& c : cases) {
    // No road, for the id of the entry that is well formed, for the id of the
    // entry that is not, and for an id that has only the browser-wide road.
    for (uint32_t id : {0u, 1u, 2u, 7u, 4294967295u}) {
      EXPECT_TRUE(StealthTestRoadOf(c.mMalformed, id).isNothing())
          << "[" << c.mMalformed << "] id " << id;
      EXPECT_TRUE(StealthTestIsMalformed(c.mMalformed, id))
          << "[" << c.mMalformed << "] id " << id;
    }
    // Control: with the one fault mended, the value gives a road.
    EXPECT_TRUE(StealthTestRoadOf(c.mMended, c.mMendedId).isSome())
        << "[" << c.mMended << "] id " << c.mMendedId;
    EXPECT_FALSE(StealthTestIsMalformed(c.mMended, c.mMendedId))
        << "[" << c.mMended << "] id " << c.mMendedId;
  }
  // A well-formed browser-wide road beside a malformed entry is not read in
  // part: the context that would have had it gets none, and without the
  // malformed entry it has it.
  EXPECT_TRUE(StealthTestRoadOf("*=name,v4;2=bogus", 9).isNothing());
  EXPECT_TRUE(StealthTestIsMalformed("*=name,v4;2=bogus", 9));
  EXPECT_TRUE(StealthTestRoadOf("*=name,v4;2=name,v6:2001:db8::1", 9).isSome());
  EXPECT_FALSE(StealthTestIsMalformed("*=name,v4;2=name,v6:2001:db8::1", 9));
}

TEST(StealthRoute,
     AMalformedValueIsToldApartFromNoEntryAndFromTheEmptyValue)
{
  // The empty value is no road for any id, and it is not malformed.
  for (uint32_t id : {0u, 1u, 2u, 7u, 4294967295u}) {
    bool malformed = true;
    EXPECT_TRUE(StealthRoadFrom(""_ns, id, nullptr, &malformed).isNothing())
        << "id " << id;
    EXPECT_FALSE(malformed) << "id " << id;
  }
  // A well-formed value with no entry for the id and no "*": Nothing, and not
  // malformed.
  {
    bool malformed = true;
    EXPECT_TRUE(
        StealthRoadFrom("5=name,v4"_ns, 6, nullptr, &malformed).isNothing());
    EXPECT_FALSE(malformed);
  }
  // A malformed value: Nothing for the id that has a well-formed entry beside
  // the fault, and malformed.
  {
    bool malformed = false;
    EXPECT_TRUE(StealthRoadFrom("5=name,v4;6=bogus"_ns, 5, nullptr, &malformed)
                    .isNothing());
    EXPECT_TRUE(malformed);
  }
  // The control: the same value without the fault gives the road of the id.
  {
    bool malformed = true;
    EXPECT_TRUE(
        StealthRoadFrom("5=name,v4"_ns, 5, nullptr, &malformed).isSome());
    EXPECT_FALSE(malformed);
  }
}

TEST(StealthRoute, EachKindTokenGivesItsProxyAndNoTokenGivesTheDirectLine)
{
  struct Case {
    const char* mRoads;
    StealthRouteProxy mProxy;
  };
  const Case cases[] = {
      {"1=http,name,v4", StealthRouteProxy::kHttp},
      {"1=socks4,name,v4", StealthRouteProxy::kSocks4},
      {"1=socks5,name,v4", StealthRouteProxy::kSocks5},
      // The kind can stand anywhere in the entry.
      {"1=name,v4,socks5", StealthRouteProxy::kSocks5},
      {"1=name,http,v4", StealthRouteProxy::kHttp},
      // No kind: the direct line.
      {"1=name,v4", StealthRouteProxy::kNone},
      {"1=v4", StealthRouteProxy::kNone},
  };
  for (const Case& c : cases) {
    mozilla::Maybe<StealthRoad> road = StealthTestRoadOf(c.mRoads, 1);
    ASSERT_TRUE(road.isSome()) << c.mRoads;
    EXPECT_EQ(road->mProxy, c.mProxy) << c.mRoads;
  }
  // The kind is the one of the entry that answers, not of another one.
  const char* roads = "*=http,name,v4;5=v4;6=socks5,address,v6:2001:db8::1";
  EXPECT_EQ(StealthTestRoadOf(roads, 5)->mProxy, StealthRouteProxy::kNone);
  EXPECT_EQ(StealthTestRoadOf(roads, 6)->mProxy, StealthRouteProxy::kSocks5);
  EXPECT_EQ(StealthTestRoadOf(roads, 7)->mProxy, StealthRouteProxy::kHttp);
}

TEST(StealthRoute, TheFormsOfTheDirectLineAreNeitherAskedNorForbidden)
{
  // No kind of proxy: a family is all an entry needs, and the forms it lists
  // are read as they are.
  mozilla::Maybe<StealthRoad> bare = StealthTestRoadOf("1=v6:2001:db8::1", 1);
  ASSERT_TRUE(bare.isSome());
  EXPECT_EQ(bare->mProxy, StealthRouteProxy::kNone);
  EXPECT_FALSE(bare->mName);
  EXPECT_FALSE(bare->mAddress);
  EXPECT_TRUE(bare->mV6);
  mozilla::Maybe<StealthRoad> forms =
      StealthTestRoadOf("1=name,address,v4", 1);
  ASSERT_TRUE(forms.isSome());
  EXPECT_EQ(forms->mProxy, StealthRouteProxy::kNone);
  EXPECT_TRUE(forms->mName && forms->mAddress);
  // Control: a family is still needed with no kind and with a kind, and with
  // a kind the forms are not asked: the entry with none is the road nothing
  // was measured on (AProxyThatWasNotMeasuredGoesByName).
  EXPECT_TRUE(StealthTestRoadOf("1=name,address", 1).isNothing());
  // "port80" is no word of the grammar.
  EXPECT_TRUE(StealthTestRoadOf("1=port80,v4", 1).isNothing());
  EXPECT_TRUE(StealthTestRoadOf("1=v4", 1).isSome());
  EXPECT_TRUE(StealthTestRoadOf("1=socks5,name,address", 1).isNothing());
  EXPECT_TRUE(StealthTestRoadOf("1=socks5", 1).isNothing());
  EXPECT_TRUE(StealthTestRoadOf("1=socks5,v4", 1).isSome());
  EXPECT_TRUE(StealthTestRoadOf("1=socks5,name,v4", 1).isSome());
  EXPECT_TRUE(StealthTestRoadOf("1=socks5,address,v4", 1).isSome());
}

// The row "a road with a proxy that accepts no form is malformed" of
// AMalformedListGivesNoRoadToAnyContext, turned: the road of a proxy nothing
// was measured on (the core could not measure the exit, every form is
// unmeasured) has a kind and a family and no form token. It is a road, not a
// malformed value. Through HTTP and SOCKS5 it goes by name, as the retail
// sends the name to those proxies (the CONNECT of an HTTP proxy,
// network.proxy.socks5_remote_dns true). SOCKS4 is its own case below
// (AnUnmeasuredSocks4GoesByItsIPv4AddressAsTheRetail).
TEST(StealthRoute, AProxyThatWasNotMeasuredGoesByName)
{
  struct Case {
    const char* mRoads;
    uint32_t mId;
    StealthRouteProxy mProxy;
  };
  const Case cases[] = {
      {"1=socks5,v4;2=name,v4", 1, StealthRouteProxy::kSocks5},
      {"1=http,v6:2001:db8::1;2=name,v4", 1, StealthRouteProxy::kHttp},
      {"*=socks5,v4,v6:2001:db8::1;2=name,v4", 7, StealthRouteProxy::kSocks5},
  };
  for (const Case& c : cases) {
    EXPECT_FALSE(StealthTestIsMalformed(c.mRoads, c.mId))
        << "[" << c.mRoads << "] id " << c.mId;
    mozilla::Maybe<StealthRoad> road = StealthTestRoadOf(c.mRoads, c.mId);
    ASSERT_TRUE(road.isSome()) << "[" << c.mRoads << "] id " << c.mId;
    EXPECT_EQ(road->mProxy, c.mProxy);
    EXPECT_FALSE(road->mName);
    EXPECT_FALSE(road->mAddress);
    StealthRoute route =
        StealthRouteFor(*road, StealthRouteDestination::kName);
    EXPECT_TRUE(route.mNameToProxy) << "[" << c.mRoads << "]";
    EXPECT_TRUE(route.mHoldForLookup) << "[" << c.mRoads << "]";
    EXPECT_FALSE(route.mAddressV4);
    EXPECT_FALSE(route.mAddressV6);
  }
  // A family is still needed: the same kind with no family is malformed.
  EXPECT_TRUE(StealthTestIsMalformed("1=socks5;2=name,v4", 1));
}

// A SOCKS4 proxy, measured or not, receives the IPv4 address and never the
// name: the retail resolves itself and sends the address
// (network.proxy.socks_remote_dns is false, StaticPrefList.yaml), so a name
// would be SOCKS4a, which the retail never sends. Nothing waits: the transport
// resolves, as on any SOCKS road that receives addresses. SOCKS4 has no IPv6,
// so an exit with IPv6 alone gives no form of ours at all, and the transport
// goes on as it does today; never a name.
TEST(StealthRoute, AnUnmeasuredSocks4GoesByItsIPv4AddressAsTheRetail)
{
  for (const char* roads :
       {"*=socks4,v4,v6:2001:db8::1;2=name,v4", "*=socks4,name,v4,v6:2001:db8::1"}) {
    EXPECT_FALSE(StealthTestIsMalformed(roads, 7)) << roads;
    mozilla::Maybe<StealthRoad> road = StealthTestRoadOf(roads, 7);
    ASSERT_TRUE(road.isSome()) << roads;
    EXPECT_EQ(road->mProxy, StealthRouteProxy::kSocks4);
    EXPECT_FALSE(road->mAddress) << roads;
    StealthRoute name = StealthRouteFor(*road, StealthRouteDestination::kName);
    EXPECT_FALSE(name.mNameToProxy) << roads;
    EXPECT_FALSE(name.mHoldForLookup) << roads;
    EXPECT_TRUE(name.mAddressV4) << roads;
    EXPECT_FALSE(name.mAddressV6) << roads;
    // The DoH server goes by the IPv4 literal of its bootstrap, never by name.
    StealthRoute doh =
        StealthRouteFor(*road, StealthRouteDestination::kTheDoHServer);
    EXPECT_FALSE(doh.mNameToProxy) << roads;
    EXPECT_FALSE(doh.mHoldForLookup) << roads;
  }
  // An exit with IPv6 alone: SOCKS4 has no IPv6, and still no name.
  mozilla::Maybe<StealthRoad> v6 = StealthTestRoadOf("1=socks4,address,v6:2001:db8::1", 1);
  ASSERT_TRUE(v6.isSome());
  for (StealthRouteDestination destination : kStealthTestDestinations) {
    StealthRoute route = StealthRouteFor(*v6, destination);
    EXPECT_FALSE(route.mNameToProxy);
    EXPECT_FALSE(route.mHoldForLookup);
    EXPECT_FALSE(route.mAddressV4);
    EXPECT_FALSE(route.mAddressV6);
  }
  // Control: HTTP and SOCKS5 on the same unmeasured road go by name.
  for (const char* roads : {"*=http,v4,v6:2001:db8::1", "*=socks5,v4,v6:2001:db8::1"}) {
    mozilla::Maybe<StealthRoad> road = StealthTestRoadOf(roads, 7);
    ASSERT_TRUE(road.isSome()) << roads;
    StealthRoute name = StealthRouteFor(*road, StealthRouteDestination::kName);
    EXPECT_TRUE(name.mNameToProxy) << roads;
    EXPECT_TRUE(name.mHoldForLookup) << roads;
    EXPECT_FALSE(name.mAddressV4) << roads;
  }
}

TEST(StealthRoute, TheAnswerSaysWhetherItIsTheOwnEntryOfTheContext)
{
  const char* roads = "*=http,name,v4;5=socks5,address,v6:2001:db8::1";
  bool own = false;
  // The own entry.
  mozilla::Maybe<StealthRoad> mine =
      StealthRoadFrom(nsDependentCString(roads), 5, &own);
  ASSERT_TRUE(mine.isSome());
  EXPECT_TRUE(own);
  EXPECT_EQ(mine->mProxy, StealthRouteProxy::kSocks5);
  // The entry "*" answers another id, and it is not an own entry.
  own = true;
  mozilla::Maybe<StealthRoad> browserWide =
      StealthRoadFrom(nsDependentCString(roads), 6, &own);
  ASSERT_TRUE(browserWide.isSome());
  EXPECT_FALSE(own);
  EXPECT_EQ(browserWide->mProxy, StealthRouteProxy::kHttp);
  // No entry at all: Nothing, not own.
  own = true;
  EXPECT_TRUE(
      StealthRoadFrom(nsDependentCString("5=name,v4"), 6, &own).isNothing());
  EXPECT_FALSE(own);
  // A malformed value: Nothing, not own, even for the id of a good entry.
  own = true;
  EXPECT_TRUE(
      StealthRoadFrom(nsDependentCString("5=name,v4;6=bogus"), 5, &own)
          .isNothing());
  EXPECT_FALSE(own);
  // The id 0 is an id like the others, and "*" is never its own entry.
  own = false;
  ASSERT_TRUE(
      StealthRoadFrom(nsDependentCString("0=name,v4;*=name,v6:2001:db8::1"), 0, &own)
          .isSome());
  EXPECT_TRUE(own);
  own = true;
  ASSERT_TRUE(
      StealthRoadFrom(nsDependentCString("*=name,v6:2001:db8::1"), 0, &own).isSome());
  EXPECT_FALSE(own);
}

TEST(StealthRoute, AFullRoadSendsTheAddress)
{
  StealthRoad road = StealthTestFullRoad();
  StealthRoad withoutAddress = road;
  withoutAddress.mAddress = false;
  for (StealthRouteProxy proxy : kStealthTestTunnelProxies) {
    StealthRoute route =
        StealthTestRouteOf(proxy, road, StealthRouteDestination::kName);
    // Only an HTTP proxy waits for our lookup on a road that accepts
    // addresses; SOCKS takes the address from the lookup of the transport.
    EXPECT_EQ(route.mHoldForLookup, proxy == StealthRouteProxy::kHttp);
    EXPECT_FALSE(route.mNameToProxy);
    EXPECT_TRUE(route.mAddressV4);
    EXPECT_TRUE(route.mAddressV6);
    // Control: the same road that refuses addresses sends the name.
    StealthRoute control = StealthTestRouteOf(
        proxy, withoutAddress, StealthRouteDestination::kName);
    EXPECT_TRUE(control.mHoldForLookup);
    EXPECT_TRUE(control.mNameToProxy);
    EXPECT_FALSE(control.mAddressV4);
    EXPECT_FALSE(control.mAddressV6);
  }
}

TEST(StealthRoute, ANamesOnlyRoadSendsTheNameAfterOurLookup)
{
  StealthRoad road = StealthTestNamesRoad();
  StealthRoad withAddress = road;
  withAddress.mAddress = true;
  for (StealthRouteProxy proxy : kStealthTestTunnelProxies) {
    StealthRoute route =
        StealthTestRouteOf(proxy, road, StealthRouteDestination::kName);
    EXPECT_TRUE(route.mHoldForLookup);
    EXPECT_TRUE(route.mNameToProxy);
    EXPECT_FALSE(route.mAddressV4);
    EXPECT_FALSE(route.mAddressV6);
    EXPECT_FALSE(route.mFamilyV6);
    // Control: the same road with the address accepted sends the address.
    StealthRoute control = StealthTestRouteOf(
        proxy, withAddress, StealthRouteDestination::kName);
    EXPECT_FALSE(control.mNameToProxy);
    EXPECT_TRUE(control.mAddressV4);
    EXPECT_FALSE(control.mAddressV6);
  }
}

TEST(StealthRoute, TheDoHServerGoesByItsAddressOnlyWhereTheExitHasIPv4)
{
  StealthRoad full = StealthTestFullRoad();
  StealthRoad v6Only = StealthTestFullRoad();
  v6Only.mV4 = false;
  StealthRoad names = StealthTestNamesRoad();
  for (StealthRouteProxy proxy : kStealthTestTunnelProxies) {
    StealthRoute both = StealthTestRouteOf(
        proxy, full, StealthRouteDestination::kTheDoHServer);
    EXPECT_FALSE(both.mNameToProxy);
    EXPECT_FALSE(both.mHoldForLookup);
    // The exit with no IPv4 reaches it by name, though it accepts addresses.
    StealthRoute noV4 = StealthTestRouteOf(
        proxy, v6Only, StealthRouteDestination::kTheDoHServer);
    EXPECT_TRUE(noV4.mNameToProxy);
    EXPECT_FALSE(noV4.mHoldForLookup);
    // A road that refuses addresses reaches it by name, though the exit has
    // IPv4.
    StealthRoute namesOnly = StealthTestRouteOf(
        proxy, names, StealthRouteDestination::kTheDoHServer);
    EXPECT_TRUE(namesOnly.mNameToProxy);
    EXPECT_FALSE(namesOnly.mHoldForLookup);
    // Control: a name on a road that refuses addresses waits for our lookup,
    // the DoH server does not.
    EXPECT_TRUE(
        StealthTestRouteOf(proxy, names, StealthRouteDestination::kName)
            .mHoldForLookup);
  }
}

TEST(StealthRoute, TheFamiliesAreThoseOfTheExit)
{
  // C1 has IPv4, C2 both, C3 IPv6.
  const StealthRoad c1 = StealthTestRoad(true, true, true, false);
  const StealthRoad c2 = StealthTestRoad(true, true, true, true);
  const StealthRoad c3 = StealthTestRoad(true, true, false, true);
  for (StealthRouteProxy proxy : kStealthTestTunnelProxies) {
    StealthRoute r1 =
        StealthTestRouteOf(proxy, c1, StealthRouteDestination::kName);
    EXPECT_FALSE(r1.mFamilyV6);
    EXPECT_TRUE(r1.mAddressV4);
    EXPECT_FALSE(r1.mAddressV6);
    StealthRoute r2 =
        StealthTestRouteOf(proxy, c2, StealthRouteDestination::kName);
    EXPECT_TRUE(r2.mFamilyV6);
    EXPECT_TRUE(r2.mAddressV4);
    EXPECT_TRUE(r2.mAddressV6);
    StealthRoute r3 =
        StealthTestRouteOf(proxy, c3, StealthRouteDestination::kName);
    EXPECT_TRUE(r3.mFamilyV6);
    EXPECT_FALSE(r3.mAddressV4);
    EXPECT_TRUE(r3.mAddressV6);
    // A road that accepts only names has the families of its exit and no
    // address bit; the control is C1 above, the same exit with addresses.
    StealthRoute names = StealthTestRouteOf(proxy, StealthTestNamesRoad(),
                                            StealthRouteDestination::kName);
    EXPECT_FALSE(names.mFamilyV6);
    EXPECT_FALSE(names.mAddressV4);
    EXPECT_FALSE(names.mAddressV6);
  }
}

TEST(StealthRoute, WithoutAProxyTheSystemResolvesAsTheRetail)
{
  StealthRoad v4 = StealthTestRoad(true, true, true, false);
  StealthRoad v6 = StealthTestRoad(true, true, false, true);
  for (StealthRouteDestination destination : kStealthTestDestinations) {
    StealthRoute r4 =
        StealthTestRouteOf(StealthRouteProxy::kNone, v4, destination);
    EXPECT_FALSE(r4.mHoldForLookup);
    EXPECT_FALSE(r4.mNameToProxy);
    EXPECT_FALSE(r4.mAddressV4);
    EXPECT_FALSE(r4.mAddressV6);
    EXPECT_FALSE(r4.mFamilyV6);
    StealthRoute r6 =
        StealthTestRouteOf(StealthRouteProxy::kNone, v6, destination);
    EXPECT_TRUE(r6.mFamilyV6);
    // Control: the same road behind a proxy gives the proxy an address.
    EXPECT_TRUE(
        StealthTestRouteOf(StealthRouteProxy::kSocks5, v4, destination)
            .mAddressV4);
  }
}

TEST(StealthRoute, AnAddressDestinationGoesAsWritten)
{
  for (const StealthRoad& road :
       {StealthTestFullRoad(), StealthTestNamesRoad()}) {
    for (StealthRouteProxy proxy : kStealthTestTunnelProxies) {
      StealthRoute route =
          StealthTestRouteOf(proxy, road, StealthRouteDestination::kAddress);
      EXPECT_FALSE(route.mHoldForLookup);
      EXPECT_FALSE(route.mNameToProxy);
      // Control: a name on the same road waits for our lookup when the proxy
      // is HTTP or the road does not accept addresses.
      EXPECT_EQ(
          StealthTestRouteOf(proxy, road, StealthRouteDestination::kName)
              .mHoldForLookup,
          proxy == StealthRouteProxy::kHttp || !road.mAddress);
    }
  }
}

TEST(StealthRoute, ASocksRoadThatAcceptsAddressesDoesNotWaitForOurLookup)
{
  StealthRoad road = StealthTestFullRoad();
  StealthRoad namesOnly = StealthTestNamesRoad();
  for (StealthRouteProxy socks :
       {StealthRouteProxy::kSocks5, StealthRouteProxy::kSocks4}) {
    // The road accepts addresses: nothing waits, whatever is asked for.
    for (StealthRouteDestination destination : kStealthTestDestinations) {
      EXPECT_FALSE(StealthTestRouteOf(socks, road, destination).mHoldForLookup);
    }
    // Control: the same proxy on a road that refuses addresses receives the
    // name, and a name waits for our lookup; but SOCKS4, which never receives
    // a name (AnUnmeasuredSocks4GoesByItsIPv4AddressAsTheRetail), receives the
    // IPv4 address there too, and nothing waits.
    StealthRoute control =
        StealthTestRouteOf(socks, namesOnly, StealthRouteDestination::kName);
    const bool socks4 = socks == StealthRouteProxy::kSocks4;
    EXPECT_EQ(control.mNameToProxy, !socks4);
    EXPECT_EQ(control.mHoldForLookup, !socks4);
    EXPECT_EQ(control.mAddressV4, socks4);
  }
  // An HTTP proxy waits for a name on both roads.
  EXPECT_TRUE(StealthTestRouteOf(StealthRouteProxy::kHttp, road,
                                 StealthRouteDestination::kName)
                  .mHoldForLookup);
  EXPECT_TRUE(StealthTestRouteOf(StealthRouteProxy::kHttp, namesOnly,
                                 StealthRouteDestination::kName)
                  .mHoldForLookup);
}

TEST(StealthRoute, TheKindOfTheProxyComesFromTheEntryOfTheRoad)
{
  // The same exit and forms, read from entries that differ only in their kind.
  struct Case {
    const char* mRoads;
    bool mHold;
  };
  const Case cases[] = {
      {"1=http,address,v4", true},
      {"1=socks5,address,v4", false},
      {"1=socks4,address,v4", false},
      {"1=socks5,name,v4", true},
  };
  for (const Case& c : cases) {
    mozilla::Maybe<StealthRoad> road = StealthTestRoadOf(c.mRoads, 1);
    ASSERT_TRUE(road.isSome()) << c.mRoads;
    StealthRoute route =
        StealthRouteFor(*road, StealthRouteDestination::kName);
    EXPECT_EQ(route.mHoldForLookup, c.mHold) << c.mRoads;
  }
  // Control: the entry with no kind is the direct line.
  mozilla::Maybe<StealthRoad> direct =
      StealthTestRoadOf("1=address,v4", 1);
  ASSERT_TRUE(direct.isSome());
  StealthRoute route =
      StealthRouteFor(*direct, StealthRouteDestination::kName);
  EXPECT_FALSE(route.mHoldForLookup);
}

// The registry lives in a pref, and StealthRoadOf reads it: the road of a
// context, and the three ways to get no road told apart, as StealthRoadFrom
// tells them (the malformed value is a fault of the writer and the readers of
// the connection do not take it for the direct line). Each case starts with
// both out parameters set to the wrong answer, so a reader that leaves one
// alone is seen.
TEST(StealthRoute, TheRoadFromThePrefTellsAMalformedValueApartFromNoRoad)
{
  struct Case {
    const char* mValue;
    uint32_t mId;
    bool mRoad;
    bool mMalformed;
    bool mOwn;
  };
  const Case cases[] = {
      // Malformed: no road for any id, even beside a good entry.
      {"0=garbage", 0, false, true, false},
      {"0=garbage", 7, false, true, false},
      {"5=name,v4;6=bogus", 5, false, true, false},
      {"*=http,v4;2=bogus", 9, false, true, false},
      {"1=http,name;2=name,v4", 2, false, true, false},
      // The empty value: no road yet, and not malformed.
      {"", 0, false, false, false},
      // Well formed, no entry for the id and no "*": no road, not malformed.
      {"5=name,v4", 6, false, false, false},
      // Well formed, with the entry of the id and with "*".
      {"6=socks5,name,v4", 6, true, false, true},
      {"*=http,v4", 6, true, false, false},
      {"0=http,v4;*=socks5,v4", 0, true, false, true},
  };
  for (const Case& c : cases) {
    StealthTestRoadsGuard roads(c.mValue);
    bool malformed = !c.mMalformed;
    bool own = !c.mOwn;
    mozilla::Maybe<StealthRoad> road = StealthRoadOf(c.mId, &own, &malformed);
    EXPECT_EQ(road.isSome(), c.mRoad) << "[" << c.mValue << "] id " << c.mId;
    EXPECT_EQ(malformed, c.mMalformed) << "[" << c.mValue << "] id " << c.mId;
    EXPECT_EQ(own, c.mOwn) << "[" << c.mValue << "] id " << c.mId;
  }
  // The control: the forms that exist today still answer as they did, and
  // StealthRoadOf agrees with StealthRoadFrom on the same text.
  {
    StealthTestRoadsGuard roads("6=socks5,name,v4;*=http,v4");
    bool own = false;
    mozilla::Maybe<StealthRoad> mine = StealthRoadOf(6, &own);
    ASSERT_TRUE(mine.isSome());
    EXPECT_TRUE(own);
    EXPECT_EQ(mine->mProxy, StealthRouteProxy::kSocks5);
    EXPECT_TRUE(StealthRoadOf(6).isSome());
    mozilla::Maybe<StealthRoad> other = StealthRoadOf(9, &own);
    ASSERT_TRUE(other.isSome());
    EXPECT_FALSE(own);
    EXPECT_EQ(other->mProxy, StealthRouteProxy::kHttp);
  }
}

// The one implementation Juggler asks (through XPCOM) whether the proxy of a
// record is told the name: StealthRouteFor of the road of ONE entry, as
// Juggler's roadEntry writes it (tokens only, no key), for a name or for the
// DoH server. Pure: a table, one literal row per case: the entry, whether the
// question is for the server of the DoH, and the answer. Every kind of proxy
// (none, http, socks4, socks5) with every subset of the forms, every set of
// families, then the entries that are not a road. The table is
// read as text by juggler/tests/
// the_model_of_the_engines_rule_answers_as_the_table_of_its_gtest.test.mjs,
// which checks the model of this rule in the tests of Juggler against it: a row
// is one line in the form {"<entry>", <true|false>, Told::k<...>}, and nothing
// else stands between the two markers but comments and blank lines.
TEST(StealthRoute, TheNameGoesToTheProxyWhereTheRoadSendsItAndNowhereElse)
{
  enum class Told { kTheName, kNotTheName, kMalformed };
  struct Row {
    const char* mEntry;
    bool mTheDoHServer;
    Told mAnswer;
  };
  constexpr size_t kRowsOfTheTable = 190;
  // BEGIN-TABLE(the name goes to the proxy)
  // clang-format off
  static constexpr Row kTable[] = {
      // No kind of proxy: the direct line, nothing goes to a proxy, whatever
      // the forms and the exit say (StealthRoute.cpp:222-227).
      {"v4", false, Told::kNotTheName},
      {"v4", true, Told::kNotTheName},
      {"v6:2001:db8::1", false, Told::kNotTheName},
      {"v6:2001:db8::1", true, Told::kNotTheName},
      {"v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"v4,v6:2001:db8::1", true, Told::kNotTheName},
      {"address,v4", false, Told::kNotTheName},
      {"address,v4", true, Told::kNotTheName},
      {"address,v6:2001:db8::1", false, Told::kNotTheName},
      {"address,v6:2001:db8::1", true, Told::kNotTheName},
      {"address,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"address,v4,v6:2001:db8::1", true, Told::kNotTheName},
      {"name,v4", false, Told::kNotTheName},
      {"name,v4", true, Told::kNotTheName},
      {"name,v6:2001:db8::1", false, Told::kNotTheName},
      {"name,v6:2001:db8::1", true, Told::kNotTheName},
      {"name,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"name,v4,v6:2001:db8::1", true, Told::kNotTheName},
      {"name,address,v4", false, Told::kNotTheName},
      {"name,address,v4", true, Told::kNotTheName},
      {"name,address,v6:2001:db8::1", false, Told::kNotTheName},
      {"name,address,v6:2001:db8::1", true, Told::kNotTheName},
      {"name,address,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"name,address,v4,v6:2001:db8::1", true, Told::kNotTheName},
      // HTTP: a CONNECT names the origin (nsHttpConnection.cpp:2055-2067), so
      // the name goes to the proxy where the road accepts no address; the DoH
      // server goes by name unless the road has both address and v4.
      {"http,v4", false, Told::kTheName},
      {"http,v4", true, Told::kTheName},
      {"http,v6:2001:db8::1", false, Told::kTheName},
      {"http,v6:2001:db8::1", true, Told::kTheName},
      {"http,v4,v6:2001:db8::1", false, Told::kTheName},
      {"http,v4,v6:2001:db8::1", true, Told::kTheName},
      {"http,address,v4", false, Told::kNotTheName},
      {"http,address,v4", true, Told::kNotTheName},
      {"http,address,v6:2001:db8::1", false, Told::kNotTheName},
      {"http,address,v6:2001:db8::1", true, Told::kTheName},
      {"http,address,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"http,address,v4,v6:2001:db8::1", true, Told::kNotTheName},
      {"http,name,v4", false, Told::kTheName},
      {"http,name,v4", true, Told::kTheName},
      {"http,name,v6:2001:db8::1", false, Told::kTheName},
      {"http,name,v6:2001:db8::1", true, Told::kTheName},
      {"http,name,v4,v6:2001:db8::1", false, Told::kTheName},
      {"http,name,v4,v6:2001:db8::1", true, Told::kTheName},
      {"http,name,address,v4", false, Told::kNotTheName},
      {"http,name,address,v4", true, Told::kNotTheName},
      {"http,name,address,v6:2001:db8::1", false, Told::kNotTheName},
      {"http,name,address,v6:2001:db8::1", true, Told::kTheName},
      {"http,name,address,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"http,name,address,v4,v6:2001:db8::1", true, Told::kNotTheName},
      // SOCKS4 never receives a name: network.proxy.socks_remote_dns is false
      // (StaticPrefList.yaml:16027-16030), the retail sends the IPv4 address.
      {"socks4,v4", false, Told::kNotTheName},
      {"socks4,v4", true, Told::kNotTheName},
      {"socks4,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks4,v6:2001:db8::1", true, Told::kNotTheName},
      {"socks4,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks4,v4,v6:2001:db8::1", true, Told::kNotTheName},
      {"socks4,address,v4", false, Told::kNotTheName},
      {"socks4,address,v4", true, Told::kNotTheName},
      {"socks4,address,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks4,address,v6:2001:db8::1", true, Told::kNotTheName},
      {"socks4,address,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks4,address,v4,v6:2001:db8::1", true, Told::kNotTheName},
      {"socks4,name,v4", false, Told::kNotTheName},
      {"socks4,name,v4", true, Told::kNotTheName},
      {"socks4,name,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks4,name,v6:2001:db8::1", true, Told::kNotTheName},
      {"socks4,name,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks4,name,v4,v6:2001:db8::1", true, Told::kNotTheName},
      {"socks4,name,address,v4", false, Told::kNotTheName},
      {"socks4,name,address,v4", true, Told::kNotTheName},
      {"socks4,name,address,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks4,name,address,v6:2001:db8::1", true, Told::kNotTheName},
      {"socks4,name,address,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks4,name,address,v4,v6:2001:db8::1", true, Told::kNotTheName},
      // SOCKS5: network.proxy.socks5_remote_dns is true
      // (StaticPrefList.yaml:16020), so the name goes to the proxy where the
      // road accepts no address; the DoH server goes by name unless the road
      // has both address and v4.
      {"socks5,v4", false, Told::kTheName},
      {"socks5,v4", true, Told::kTheName},
      {"socks5,v6:2001:db8::1", false, Told::kTheName},
      {"socks5,v6:2001:db8::1", true, Told::kTheName},
      {"socks5,v4,v6:2001:db8::1", false, Told::kTheName},
      {"socks5,v4,v6:2001:db8::1", true, Told::kTheName},
      {"socks5,address,v4", false, Told::kNotTheName},
      {"socks5,address,v4", true, Told::kNotTheName},
      {"socks5,address,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks5,address,v6:2001:db8::1", true, Told::kTheName},
      {"socks5,address,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks5,address,v4,v6:2001:db8::1", true, Told::kNotTheName},
      {"socks5,name,v4", false, Told::kTheName},
      {"socks5,name,v4", true, Told::kTheName},
      {"socks5,name,v6:2001:db8::1", false, Told::kTheName},
      {"socks5,name,v6:2001:db8::1", true, Told::kTheName},
      {"socks5,name,v4,v6:2001:db8::1", false, Told::kTheName},
      {"socks5,name,v4,v6:2001:db8::1", true, Told::kTheName},
      {"socks5,name,address,v4", false, Told::kNotTheName},
      {"socks5,name,address,v4", true, Told::kNotTheName},
      {"socks5,name,address,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks5,name,address,v6:2001:db8::1", true, Told::kTheName},
      {"socks5,name,address,v4,v6:2001:db8::1", false, Told::kNotTheName},
      {"socks5,name,address,v4,v6:2001:db8::1", true, Told::kNotTheName},
      // The tokens in an order roadEntry never writes: the engine reads them
      // in any order (StealthRoute.cpp:76-115), so the answer is the same.
      {"v4,socks5,name", false, Told::kTheName},
      {"v4,socks5,name", true, Told::kTheName},
      {"v6:2001:db8::1,address,http,v4", false, Told::kNotTheName},
      {"v6:2001:db8::1,address,http,v4", true, Told::kNotTheName},
      // Not a road, whatever the destination: the engine says malformed and
      // answers false (StealthRoute.cpp:131 for no family, 87-89 for two kinds,
      // 98-100 for a token twice, 107-109 for an unknown or empty token,
      // 272-273 for ";" or "=").
      {"garbage", false, Told::kMalformed},
      {"garbage", true, Told::kMalformed},
      {"", false, Told::kMalformed},
      {"", true, Told::kMalformed},
      {"http", false, Told::kMalformed},
      {"http", true, Told::kMalformed},
      {"http,name", false, Told::kMalformed},
      {"http,name", true, Told::kMalformed},
      {"http,socks5,v4", false, Told::kMalformed},
      {"http,socks5,v4", true, Told::kMalformed},
      {"http,v4,v4", false, Told::kMalformed},
      {"http,v4,v4", true, Told::kMalformed},
      {"http, v4", false, Told::kMalformed},
      {"http, v4", true, Told::kMalformed},
      {"HTTP,v4", false, Told::kMalformed},
      {"HTTP,v4", true, Told::kMalformed},
      {"http,v4,", false, Told::kMalformed},
      {"http,v4,", true, Told::kMalformed},
      {",http,v4", false, Told::kMalformed},
      {",http,v4", true, Told::kMalformed},
      {"0=http,v4", false, Told::kMalformed},
      {"0=http,v4", true, Told::kMalformed},
      {"http,v4;1=socks5,v4", false, Told::kMalformed},
      {"http,v4;1=socks5,v4", true, Told::kMalformed},
      {"http,v4;", false, Told::kMalformed},
      {"http,v4;", true, Told::kMalformed},
      {";", false, Told::kMalformed},
      {";", true, Told::kMalformed},
      {"=", false, Told::kMalformed},
      {"=", true, Told::kMalformed},
      {"*=http,v4", false, Told::kMalformed},
      {"*=http,v4", true, Told::kMalformed},
      {"name,address", false, Told::kMalformed},
      {"name,address", true, Told::kMalformed},
      {"socks5", false, Told::kMalformed},
      {"socks5", true, Told::kMalformed},
      {"socks4,name", false, Told::kMalformed},
      {"socks4,name", true, Told::kMalformed},
      {"http,http,v4", false, Told::kMalformed},
      {"http,http,v4", true, Told::kMalformed},
      {"socks4,socks5,v4", false, Told::kMalformed},
      {"socks4,socks5,v4", true, Told::kMalformed},
      {"socks5,name,socks4,v6:2001:db8::1", false, Told::kMalformed},
      {"socks5,name,socks4,v6:2001:db8::1", true, Told::kMalformed},
      {"v4,v4", false, Told::kMalformed},
      {"v4,v4", true, Told::kMalformed},
      {"socks5,name,name,v4", false, Told::kMalformed},
      {"socks5,name,name,v4", true, Told::kMalformed},
      {"socks5,v4,v6:2001:db8::1,v4", false, Told::kMalformed},
      {"socks5,v4,v6:2001:db8::1,v4", true, Told::kMalformed},
      {"https,v4", false, Told::kMalformed},
      {"https,v4", true, Told::kMalformed},
      {"socks,v4", false, Told::kMalformed},
      {"socks,v4", true, Told::kMalformed},
      {"http,v4x", false, Told::kMalformed},
      {"http,v4x", true, Told::kMalformed},
      {"http,v5", false, Told::kMalformed},
      {"http,v5", true, Told::kMalformed},
      {"http,tcp,v4", false, Told::kMalformed},
      {"http,tcp,v4", true, Told::kMalformed},
      {"http,v4,v6:2001:db8::1,v", false, Told::kMalformed},
      {"http,v4,v6:2001:db8::1,v", true, Told::kMalformed},
      {"Socks5,v4", false, Told::kMalformed},
      {"Socks5,v4", true, Told::kMalformed},
      {"http,NAME,v4", false, Told::kMalformed},
      {"http,NAME,v4", true, Told::kMalformed},
      {"http,,v4", false, Told::kMalformed},
      {"http,,v4", true, Told::kMalformed},
      {",", false, Told::kMalformed},
      {",", true, Told::kMalformed},
      {",,", false, Told::kMalformed},
      {",,", true, Told::kMalformed},
      {"http,v4,,", false, Told::kMalformed},
      {"http,v4,,", true, Told::kMalformed},
      {"socks5,v4,v6:2001:db8::1,", false, Told::kMalformed},
      {"socks5,v4,v6:2001:db8::1,", true, Told::kMalformed},
      // The DoH of the road did not answer (doh-none): a road that takes both
      // forms is told the name; SOCKS4, a road with no name form, the direct
      // line and the DoH server answer as without the token.
      {"socks5,name,address,v4,doh-none", false, Told::kTheName},
      {"socks5,name,address,v4,doh-none", true, Told::kNotTheName},
      {"socks5,name,address,v6:2001:db8::1,doh-none", false, Told::kTheName},
      {"socks5,name,address,v6:2001:db8::1,doh-none", true, Told::kTheName},
      {"http,name,address,v4,doh-none", false, Told::kTheName},
      {"http,name,address,v4,doh-none", true, Told::kNotTheName},
      {"socks4,name,address,v4,doh-none", false, Told::kNotTheName},
      {"socks4,name,address,v4,doh-none", true, Told::kNotTheName},
      {"socks5,address,v4,doh-none", false, Told::kNotTheName},
      {"socks5,address,v4,doh-none", true, Told::kNotTheName},
      {"http,address,v4,doh-none", false, Told::kNotTheName},
      {"http,address,v4,doh-none", true, Told::kNotTheName},
      {"name,address,v4,doh-none", false, Told::kNotTheName},
      {"name,address,v4,doh-none", true, Told::kNotTheName},
  };
  // clang-format on
  // END-TABLE(the name goes to the proxy)
  static_assert(std::size(kTable) == kRowsOfTheTable,
                "kRowsOfTheTable is the number of rows of kTable");
  for (const Row& row : kTable) {
    const bool malformedAnswer = row.mAnswer == Told::kMalformed;
    bool malformed = !malformedAnswer;
    EXPECT_EQ(StealthNameGoesToTheProxy(nsDependentCString(row.mEntry),
                                        row.mTheDoHServer, &malformed),
              row.mAnswer == Told::kTheName)
        << "[" << row.mEntry << "] "
        << (row.mTheDoHServer ? "the DoH server" : "a name");
    EXPECT_EQ(malformed, malformedAnswer)
        << "[" << row.mEntry << "] "
        << (row.mTheDoHServer ? "the DoH server" : "a name");
    if (malformedAnswer) {
      continue;
    }
    // The answer is StealthRouteFor's, for the road the entry reads as: the
    // table is not a second rule.
    nsAutoCString value("0="_ns);
    value.Append(row.mEntry);
    mozilla::Maybe<StealthRoad> road = StealthRoadFrom(value, 0);
    ASSERT_TRUE(road.isSome()) << row.mEntry;
    const StealthRouteDestination destination =
        row.mTheDoHServer ? StealthRouteDestination::kTheDoHServer
                          : StealthRouteDestination::kName;
    EXPECT_EQ(StealthRouteFor(*road, destination).mNameToProxy,
              row.mAnswer == Told::kTheName)
        << "[" << row.mEntry << "] "
        << (row.mTheDoHServer ? "the DoH server" : "a name");
  }
}

// An entry that is not well formed is not a road: the engine says so, and the
// answer is false. (Juggler turns it into an error, so a record the engine
// cannot answer for refuses its command.) The control is the same entry with
// the fault mended.
TEST(StealthRoute, AMalformedEntryIsToldMalformedAndNeverNamesAnything)
{
  struct Row {
    const char* mMalformed;
    const char* mMended;
  };
  const Row rows[] = {
      {"garbage", "http,v4"},
      {"", "http,v4"},
      {"http", "http,v4"},            // an exit has a family
      {"http,name", "http,name,v4"},  // the same
      {"http,socks5,v4", "http,v4"},  // two kinds of proxy
      {"http,v4,v4", "http,v4"},      // a token twice
      {"http, v4", "http,v4"},        // a space
      {"HTTP,v4", "http,v4"},         // case
      {"http,v4,", "http,v4"},        // an empty token
      {",http,v4", "http,v4"},
  };
  for (const Row& row : rows) {
    for (bool theDoHServer : {false, true}) {
      bool malformed = false;
      EXPECT_FALSE(StealthNameGoesToTheProxy(nsDependentCString(row.mMalformed),
                                             theDoHServer, &malformed))
          << "[" << row.mMalformed << "]";
      EXPECT_TRUE(malformed) << "[" << row.mMalformed << "]";
      // The control: mended, it is a road, and an HTTP proxy with no address
      // is told the name.
      malformed = true;
      EXPECT_TRUE(StealthNameGoesToTheProxy(nsDependentCString(row.mMended),
                                            theDoHServer, &malformed))
          << "[" << row.mMended << "]";
      EXPECT_FALSE(malformed) << "[" << row.mMended << "]";
    }
  }
}

// The IPv6 of an exit is the address the road carries: the token is
// v6:<address>, the one writer (the core's measurement of the exit, through
// Juggler) puts the address there once, and the engine takes the IPv6 host
// address of a PeerConnection from it (StealthContextIPv6Of, whose gtest in
// TestStealthExitFamily.cpp reads the address itself, in its canonical text).
// Here: an entry with the token is read, wherever the token stands and however
// the address is spelled, and the family of the road (mV6) is true exactly when
// the token is there. Only fields that exist before and after the token was
// born are read, so the test builds on the code before it (where the token is
// malformed and the value gives no road).
TEST(StealthRoute, TheIPv6OfTheExitIsTheAddressTheRoadCarries)
{
  mozilla::Maybe<StealthRoad> road = StealthTestRoadOf(
      "0=socks5,name,address,v4,v6:2001:db8::1", 0);
  ASSERT_TRUE(road.isSome()) << "an entry with v6:<address> gave no road";
  EXPECT_TRUE(road->mV6);
  EXPECT_TRUE(road->mV4);
  EXPECT_EQ(road->mProxy, StealthRouteProxy::kSocks5);

  // Wherever the token stands in the entry, and however the writer spelled the
  // address.
  road = StealthTestRoadOf("*=v6:2001:0DB8:0:0:0:0:0:2,v4", 5);
  ASSERT_TRUE(road.isSome()) << "a spelled-out address gave no road";
  EXPECT_TRUE(road->mV6);
  EXPECT_TRUE(road->mV4);

  // The control: an exit with no IPv6 has no token and no family.
  road = StealthTestRoadOf("0=socks5,name,address,v4", 0);
  ASSERT_TRUE(road.isSome());
  EXPECT_FALSE(road->mV6);

  // One address per entry: the context has its own, and the entry "*" its own.
  const char* roads = "*=http,v4,v6:2001:db8::1;7=socks5,v4,v6:2001:db8::7";
  road = StealthTestRoadOf(roads, 7);
  ASSERT_TRUE(road.isSome());
  EXPECT_EQ(road->mProxy, StealthRouteProxy::kSocks5);
  EXPECT_TRUE(road->mV6);
  road = StealthTestRoadOf(roads, 8);
  ASSERT_TRUE(road.isSome());
  EXPECT_EQ(road->mProxy, StealthRouteProxy::kHttp);
  EXPECT_TRUE(road->mV6);
}

// A bare v6 says the exit has IPv6 and not which address: with one writer that
// is a fault, so the value is malformed (and with it every entry of it).
TEST(StealthRoute, AV6WithNoAddressIsMalformed)
{
  for (const char* roads : {"0=socks5,name,address,v4,v6", "0=v6", "*=v4,v6",
                            "0=socks5,v4;7=socks5,v6", "0=socks5,v4,v6:"}) {
    EXPECT_TRUE(StealthTestIsMalformed(roads, 0)) << roads;
    EXPECT_TRUE(StealthTestRoadOf(roads, 0).isNothing()) << roads;
  }
  // The control: the same entries with the address are roads.
  for (const char* roads :
       {"0=socks5,name,address,v4,v6:2001:db8::1", "0=v6:2001:db8::1",
        "*=v4,v6:2001:db8::1", "0=socks5,v4;7=socks5,v6:2001:db8::1"}) {
    EXPECT_FALSE(StealthTestIsMalformed(roads, 0)) << roads;
  }
}

// What is not the address of an exit makes the value malformed: a name, an
// IPv4 address, brackets, a zone, a character that is no digit, the unspecified
// address, the loopback, an IPv4-mapped address (in the short and in the long
// spelling), and the token twice.
TEST(StealthRoute, WhatIsNotTheIPv6AddressOfAnExitIsMalformed)
{
  for (const char* address :
       {"example.com", "192.0.2.1", "[2001:db8::1]", "2001:db8::1%eth0",
        "2001:db8::g", "::", "::1", "0:0:0:0:0:0:0:0", "0:0:0:0:0:0:0:1",
        "::ffff:192.0.2.1", "::ffff:c000:201", "0:0:0:0:0:ffff:c000:201",
        "::ffff:0.0.0.0"}) {
    nsAutoCString roads("0=socks5,name,address,v4,v6:");
    roads.Append(address);
    EXPECT_TRUE(StealthTestIsMalformed(roads.get(), 0)) << address;
    EXPECT_TRUE(StealthTestRoadOf(roads.get(), 0).isNothing()) << address;
  }
  EXPECT_TRUE(StealthTestIsMalformed(
      "0=socks5,v4,v6:2001:db8::1,v6:2001:db8::2", 0));
  // The control: an address of documentation, and a global one in its long
  // spelling, are the address of an exit.
  EXPECT_FALSE(
      StealthTestIsMalformed("0=socks5,v4,v6:2001:db8::1", 0));
  EXPECT_FALSE(StealthTestIsMalformed(
      "0=socks5,v4,v6:2a01:e0a:1f2:3450:1c5a:3790:e24b:8d1", 0));
}

// The word of a road whose DoH did not answer when the road was born (`doh-none`): a token of the entry like the others. The tests read it
// through what exists before the token does (the registry, the answer of StealthRoadFrom, StealthRouteFor), so they compile on the engine as it
// was and are red there: the word is no word of the grammar, the whole value is malformed.

// The grammar: the token is read on an entry with a kind of proxy, once; twice is a malformed entry, as any word twice, and the malformed entry
// spoils the whole value. The control of each is the same entry with the token once.
TEST(StealthRoute, TheTokenOfADoHThatDidNotAnswerIsReadOnceAndTwiceIsMalformed)
{
  for (const char* roads : {"3=http,name,v4,doh-none", "*=socks5,name,v4,doh-none", "3=socks5,name,v4,v6:2001:db8::1,doh-none",
                            "*=http,name,v4;3=socks5,name,v4,doh-none"}) {
    EXPECT_FALSE(StealthTestIsMalformed(roads, 3)) << roads;
    EXPECT_TRUE(StealthTestRoadOf(roads, 3).isSome()) << roads;
  }
  for (const char* roads : {"3=http,name,v4,doh-none,doh-none", "*=socks5,name,v4,doh-none,doh-none", "*=http,name,v4;3=socks5,v4,doh-none,doh-none"}) {
    EXPECT_TRUE(StealthTestIsMalformed(roads, 3)) << roads;
    EXPECT_TRUE(StealthTestRoadOf(roads, 3).isNothing()) << roads;
  }
  // A word that only looks like it is no word.
  for (const char* roads : {"0=http,name,v4,doh", "0=http,name,v4,none", "0=http,name,v4,doh-none:1", "0=http,name,v4,DOH-NONE"}) {
    EXPECT_TRUE(StealthTestIsMalformed(roads, 0)) << roads;
  }
}

// The token on an entry with no kind of proxy (the direct line) is read and has no effect: the system resolves, nothing waits.
// The control is the same entry with a kind of proxy, where the token is the one that matters.
TEST(StealthRoute, TheTokenOnTheDirectLineIsReadAndChangesNothing)
{
  const mozilla::Maybe<StealthRoad> line = StealthTestRoadOf("0=v4,doh-none", 0);
  ASSERT_TRUE(line.isSome()) << "the entry with the token and no kind of proxy is well formed";
  EXPECT_FALSE(StealthTestIsMalformed("0=v4,doh-none", 0));
  EXPECT_EQ(line->mProxy, StealthRouteProxy::kNone);
  for (StealthRouteDestination destination : kStealthTestDestinations) {
    const StealthRoute route = StealthRouteFor(*line, destination);
    EXPECT_FALSE(route.mHoldForLookup);
    EXPECT_FALSE(route.mNameToProxy);
  }
  const mozilla::Maybe<StealthRoad> proxied = StealthTestRoadOf("0=http,name,v4,doh-none", 0);
  ASSERT_TRUE(proxied.isSome());
  EXPECT_TRUE(StealthRouteFor(*proxied, StealthRouteDestination::kName).mNameToProxy);
}

// The effect of the token: a name through a road that sends the name is held for no lookup of ours (mHoldForLookup false), on an HTTP
// proxy, where the old rule held it on every road, and on SOCKS5, where it held it because the proxy is told the name; the proxy is told the
// name all the same. Every other fact of the road is as it was. The control is the same road with no token:
// held, as before.
TEST(StealthRoute, ANameOnARoadWhoseDoHDidNotAnswerIsHeldByNothingAndTheProxyIsStillToldTheName)
{
  struct Case {
    const char* mWhat;
    const char* mWithToken;
    const char* mWithout;
  };
  for (const Case& c : {Case{"http, names only", "0=http,name,v4,doh-none", "0=http,name,v4"},
                        Case{"http, unmeasured", "0=http,v4,doh-none", "0=http,v4"},
                        Case{"socks5, names only", "0=socks5,name,v4,doh-none", "0=socks5,name,v4"},
                        Case{"socks5, unmeasured", "0=socks5,v4,doh-none", "0=socks5,v4"}}) {
    const mozilla::Maybe<StealthRoad> control = StealthTestRoadOf(c.mWithout, 0);
    ASSERT_TRUE(control.isSome()) << c.mWhat;
    const StealthRoute held = StealthRouteFor(*control, StealthRouteDestination::kName);
    EXPECT_TRUE(held.mHoldForLookup) << c.mWhat << ": the control, with no token, is held for the lookup";
    EXPECT_TRUE(held.mNameToProxy) << c.mWhat;

    const mozilla::Maybe<StealthRoad> road = StealthTestRoadOf(c.mWithToken, 0);
    ASSERT_TRUE(road.isSome()) << c.mWhat << ": the entry with the token is well formed";
    const StealthRoute route = StealthRouteFor(*road, StealthRouteDestination::kName);
    EXPECT_FALSE(route.mHoldForLookup) << c.mWhat << ": nothing waits for a lookup of ours";
    EXPECT_TRUE(route.mNameToProxy) << c.mWhat << ": the proxy is told the name, as before";
    EXPECT_EQ(route.mAddressV4, held.mAddressV4) << c.mWhat;
    EXPECT_EQ(route.mAddressV6, held.mAddressV6) << c.mWhat;
    EXPECT_EQ(route.mFamilyV6, held.mFamilyV6) << c.mWhat;
  }
}

// The token changes the route of a name only where the road has a name form. A road with no name form, whose proxy is sent the address, keeps
// its route, and so does SOCKS4; the destinations other than a name keep their wait and their proxy on every road. The control is the
// names-only road of the test above.
TEST(StealthRoute, TheTokenChangesNothingWhereTheRoadSendsTheAddressAndNothingForOtherDestinations)
{
  struct Pair {
    const char* mWith;
    const char* mWithout;
  };
  for (const Pair& pair : {Pair{"0=http,address,v4,doh-none", "0=http,address,v4"},
                           Pair{"0=socks5,address,v4,doh-none", "0=socks5,address,v4"},
                           Pair{"0=socks4,name,v4,doh-none", "0=socks4,name,v4"}}) {
    const mozilla::Maybe<StealthRoad> with = StealthTestRoadOf(pair.mWith, 0);
    const mozilla::Maybe<StealthRoad> without = StealthTestRoadOf(pair.mWithout, 0);
    ASSERT_TRUE(with.isSome()) << pair.mWith;
    ASSERT_TRUE(without.isSome()) << pair.mWithout;
    for (StealthRouteDestination destination : kStealthTestDestinations) {
      const StealthRoute a = StealthRouteFor(*with, destination);
      const StealthRoute b = StealthRouteFor(*without, destination);
      EXPECT_EQ(a.mHoldForLookup, b.mHoldForLookup) << pair.mWith;
      EXPECT_EQ(a.mNameToProxy, b.mNameToProxy) << pair.mWith;
      EXPECT_EQ(a.mAddressV4, b.mAddressV4) << pair.mWith;
      EXPECT_EQ(a.mAddressV6, b.mAddressV6) << pair.mWith;
    }
  }
  const mozilla::Maybe<StealthRoad> names = StealthTestRoadOf("0=http,name,v4,doh-none", 0);
  ASSERT_TRUE(names.isSome());
  EXPECT_FALSE(StealthRouteFor(*names, StealthRouteDestination::kName).mHoldForLookup) << "the control: a name on a names-only road";
  EXPECT_FALSE(StealthRouteFor(*names, StealthRouteDestination::kAddress).mHoldForLookup);
  EXPECT_FALSE(StealthRouteFor(*names, StealthRouteDestination::kTheDoHServer).mHoldForLookup);
  EXPECT_TRUE(StealthRouteFor(*names, StealthRouteDestination::kTheDoHServer).mNameToProxy)
      << "the DoH server of a names-only road is still named: the token says nothing of it";
}

// A road that accepts the name and the address sends the address while its DoH answers. With the token the address would come from a lookup
// that never answers, so the road has the name alone: a name is routed as on the names-only road with the token, for every kind of proxy that
// sends names and both families. The DoH server is sent its bootstrap literal as before, which waits for no lookup. The control is the same
// road with no token.
TEST(StealthRoute, ARoadThatTakesBothFormsAndWhoseDoHDidNotAnswerHasTheNameAlone)
{
  struct Case {
    const char* mWhat;
    const char* mBothWith;
    const char* mBothWithout;
    const char* mNamesWith;
  };
  for (const Case& c :
       {Case{"http, v4", "0=http,name,address,v4,doh-none", "0=http,name,address,v4", "0=http,name,v4,doh-none"},
        Case{"http, v4 and v6", "0=http,name,address,v4,v6:2001:db8::1,doh-none", "0=http,name,address,v4,v6:2001:db8::1",
             "0=http,name,v4,v6:2001:db8::1,doh-none"},
        Case{"socks5, v4", "0=socks5,name,address,v4,doh-none", "0=socks5,name,address,v4", "0=socks5,name,v4,doh-none"},
        Case{"socks5, v6 only", "0=socks5,name,address,v6:2001:db8::1,doh-none", "0=socks5,name,address,v6:2001:db8::1",
             "0=socks5,name,v6:2001:db8::1,doh-none"}}) {
    const mozilla::Maybe<StealthRoad> with = StealthTestRoadOf(c.mBothWith, 0);
    const mozilla::Maybe<StealthRoad> without = StealthTestRoadOf(c.mBothWithout, 0);
    const mozilla::Maybe<StealthRoad> names = StealthTestRoadOf(c.mNamesWith, 0);
    ASSERT_TRUE(with.isSome() && without.isSome() && names.isSome()) << c.mWhat;

    const StealthRoute control = StealthRouteFor(*without, StealthRouteDestination::kName);
    EXPECT_FALSE(control.mNameToProxy) << c.mWhat << ": the control, with no token, is sent the address";
    EXPECT_TRUE(control.mAddressV4 || control.mAddressV6) << c.mWhat;

    const StealthRoute route = StealthRouteFor(*with, StealthRouteDestination::kName);
    const StealthRoute asNames = StealthRouteFor(*names, StealthRouteDestination::kName);
    EXPECT_TRUE(route.mNameToProxy) << c.mWhat << ": the proxy is told the name";
    EXPECT_FALSE(route.mAddressV4) << c.mWhat << ": no address of either family";
    EXPECT_FALSE(route.mAddressV6) << c.mWhat;
    EXPECT_FALSE(route.mHoldForLookup) << c.mWhat << ": nothing waits for a lookup of ours";
    EXPECT_FALSE(route.mBrowserResolvesTheOrigin) << c.mWhat;
    EXPECT_EQ(route.mNameToProxy, asNames.mNameToProxy) << c.mWhat;
    EXPECT_EQ(route.mHoldForLookup, asNames.mHoldForLookup) << c.mWhat;
    EXPECT_EQ(route.mBrowserResolvesTheOrigin, asNames.mBrowserResolvesTheOrigin) << c.mWhat;
    EXPECT_EQ(route.mFamilyV6, control.mFamilyV6) << c.mWhat;

    EXPECT_EQ(StealthRouteFor(*with, StealthRouteDestination::kTheDoHServer).mNameToProxy,
              StealthRouteFor(*without, StealthRouteDestination::kTheDoHServer).mNameToProxy)
        << c.mWhat << ": the DoH server is reached as before";
  }
}

TEST(StealthRoute, ALiteralOnARoadWhoseDoHDidNotAnswerGoesAsOnARoadThatAnswered)
{
  struct Case {
    const char* mWhat;
    const char* mWith;
    const char* mWithout;
    bool mAddressV4;
    bool mAddressV6;
  };
  for (const Case& c :
       {Case{"http, v4 and v6", "0=http,name,address,v4,v6:2001:db8::1,doh-none", "0=http,name,address,v4,v6:2001:db8::1", true, true},
        Case{"http, an exit with no IPv6", "0=http,name,address,v4,doh-none", "0=http,name,address,v4", true, false},
        Case{"socks5, v4 and v6", "0=socks5,name,address,v4,v6:2001:db8::1,doh-none", "0=socks5,name,address,v4,v6:2001:db8::1",
             true, true},
        Case{"socks5, an exit with no IPv6", "0=socks5,name,address,v4,doh-none", "0=socks5,name,address,v4", true, false},
        Case{"socks5, an exit with no IPv4", "0=socks5,name,address,v6:2001:db8::1,doh-none", "0=socks5,name,address,v6:2001:db8::1",
             false, true}}) {
    const mozilla::Maybe<StealthRoad> with = StealthTestRoadOf(c.mWith, 0);
    const mozilla::Maybe<StealthRoad> without = StealthTestRoadOf(c.mWithout, 0);
    ASSERT_TRUE(with.isSome() && without.isSome()) << c.mWhat;

    const StealthRoute route = StealthRouteFor(*with, StealthRouteDestination::kAddress);
    const StealthRoute control = StealthRouteFor(*without, StealthRouteDestination::kAddress);
    EXPECT_EQ(route.mAddressV4, c.mAddressV4) << c.mWhat << ": the IPv4 literal goes where the exit has IPv4";
    EXPECT_EQ(route.mAddressV6, c.mAddressV6) << c.mWhat << ": the IPv6 literal is refused where the exit has no IPv6";
    EXPECT_EQ(route.mAddressV4, control.mAddressV4) << c.mWhat;
    EXPECT_EQ(route.mAddressV6, control.mAddressV6) << c.mWhat;
    EXPECT_FALSE(route.mNameToProxy) << c.mWhat;
    EXPECT_FALSE(route.mHoldForLookup) << c.mWhat;
  }
}
