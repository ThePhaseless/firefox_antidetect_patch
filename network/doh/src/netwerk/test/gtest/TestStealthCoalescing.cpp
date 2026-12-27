/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// The keys that put two connections of a browser on one, behind a proxy (StealthCoalescing.h). What runs here is Mozilla's own function,
// ConnectionEntry::MaybeProcessCoalescingKeys, on real entries: without the hook at its head it makes no key behind a proxy, and every test that
// asks for one is red. The control of every case that says two connections must not meet is the text Mozilla writes for the same two with no
// proxy: it is the same for both, so what keeps them apart is the road and nothing else. network.dns.forceResolve stands for a name the DoH of the
// session answered; without it a name nobody resolved is a name the cache does not have. What a server and a page read of it is the browser test
// of the folder (the one that counts connections), which is where the address of a connection that belongs to the proxy is judged too.

#include <functional>
#include <initializer_list>

#include "gtest/gtest.h"

#include "ConnectionEntry.h"
#include "StealthConnectTestKit.h"
#include "mozilla/Components.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/RefPtr.h"
#include "mozilla/net/DNS.h"
#include "nsCOMPtr.h"
#include "nsHashKeys.h"
#include "nsHttpConnectionInfo.h"
#include "nsIDNSRecord.h"
#include "nsIDNSService.h"
#include "nsIProtocolHandler.h"
#include "nsIProtocolProxyService.h"
#include "nsIProxyInfo.h"
#include "nsNetCID.h"
#include "nsProxyInfo.h"
#include "nsReadableUtils.h"
#include "nsServiceManagerUtils.h"
#include "nsSocketTransportService2.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsTHashSet.h"
#include "nsThreadUtils.h"

using namespace mozilla;
using namespace mozilla::net;
using namespace stealth_connect_test;

namespace {

constexpr uint32_t kSendsTheName = nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST;

// Runs aFn on the socket thread, where the entries live, and waits for it.
void OnTheSocketThread(std::function<void()>&& aFn) {
  nsresult rv;
  nsCOMPtr<nsIProtocolHandler> http = do_GetService(NS_NETWORK_PROTOCOL_CONTRACTID_PREFIX "http", &rv);
  ASSERT_TRUE(NS_SUCCEEDED(rv) && http);
  nsCOMPtr<nsIEventTarget> sts = gSocketTransportService;
  ASSERT_TRUE(sts);
  // The DNS service is made on the main thread only (nsDNSService::GetSingleton answers null on any other until then). In the browser it is there
  // before any connection; here, on Windows, nothing has asked for it yet.
  nsCOMPtr<nsIDNSService> dns = mozilla::components::DNS::Service();
  ASSERT_TRUE(dns);
  NS_DispatchAndSpinEventLoopUntilComplete("TestStealthCoalescing"_ns, sts,
                                           NS_NewRunnableFunction("TestStealthCoalescing", std::move(aFn)));
}

// The record of a socket that resolved aLiteral. network.dns.forceResolve answers for literals too, so a record of another address is made before a
// test sets it; the last check says so.
already_AddRefed<nsIDNSAddrRecord> RecordOf(const char* aLiteral) {
  nsCOMPtr<nsIDNSService> dns = mozilla::components::DNS::Service();
  nsCOMPtr<nsIDNSRecord> record;
  nsresult rv = dns->ResolveNative(nsDependentCString(aLiteral), nsIDNSService::RESOLVE_OFFLINE | nsIDNSService::RESOLVE_IGNORE_SOCKS_DNS,
                                   OriginAttributes(), getter_AddRefs(record));
  EXPECT_TRUE(NS_SUCCEEDED(rv)) << aLiteral;
  nsCOMPtr<nsIDNSAddrRecord> addresses = do_QueryInterface(record);
  EXPECT_TRUE(addresses) << aLiteral;
  nsTArray<NetAddr> list;
  if (addresses) {
    EXPECT_TRUE(NS_SUCCEEDED(addresses->GetAddresses(list)));
  }
  EXPECT_TRUE(list.Length() == 1 && list[0].ToString().EqualsASCII(aLiteral)) << "the record is not the one of " << aLiteral;
  return addresses.forget();
}

// The entry of a connection, as the connection manager has it, after its first socket said it is connecting: aSocket is the record of that socket,
// null where it resolved nothing.
struct Entry {
  nsTHashSet<ConnectionEntry*> mQueue;
  RefPtr<ConnectionEntry> mEnt;
  bool mMade = false;

  Entry(nsHttpConnectionInfo* aCi, nsIDNSAddrRecord* aSocket) : mEnt(new ConnectionEntry(aCi, mQueue)) {
    mMade = mEnt->MaybeProcessCoalescingKeys(aSocket);
  }
  const nsCString& Key() const { return mEnt->mCoalescingKeys[0].mString; }
};

bool HaveAKeyInCommon(const Entry& aOne, const Entry& aOther) {
  for (const CoalescingKey& one : aOne.mEnt->mCoalescingKeys) {
    for (const CoalescingKey& other : aOther.mEnt->mCoalescingKeys) {
      if (one.mString == other.mString) {
        return true;
      }
    }
  }
  return false;
}

// The text Mozilla writes for the connection to aOrigin at aLiteral with no proxy, in the context aContext.
nsCString TextWithNoProxy(Kit& aKit, const char* aOrigin, uint32_t aContext, const char* aLiteral) {
  nsCOMPtr<nsIDNSAddrRecord> record = RecordOf(aLiteral);
  Entry direct(aKit.ConnInContext(nullptr, aOrigin, aContext), record);
  EXPECT_TRUE(direct.mMade);
  return direct.mMade ? direct.Key() : nsCString();
}

struct ProxySpec {
  const char* mType;
  const char* mHost;
  int32_t mPort;
  const char* mUser;
  const char* mPassword;
  // What tells apart two HTTP proxies with different credentials: the proxy service takes a user and a password for SOCKS alone, so the session
  // gives an HTTP proxy its credentials as a connectionIsolationKey (juggler/SessionRoute.js).
  const char* mIsolationKey;
};

already_AddRefed<nsProxyInfo> MakeProxy(const ProxySpec& aSpec, uint32_t aFlags) {
  nsCOMPtr<nsIProtocolProxyService> service = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
  nsCOMPtr<nsIProxyInfo> info;
  nsresult rv = service->NewProxyInfoWithAuth(nsDependentCString(aSpec.mType), nsDependentCString(aSpec.mHost), aSpec.mPort,
                                              nsDependentCString(aSpec.mUser), nsDependentCString(aSpec.mPassword), ""_ns,
                                              nsDependentCString(aSpec.mIsolationKey), aFlags, UINT32_MAX, nullptr, getter_AddRefs(info));
  EXPECT_TRUE(NS_SUCCEEDED(rv) && info);
  RefPtr<nsProxyInfo> proxy = static_cast<nsProxyInfo*>(info.get());
  return proxy.forget();
}

}  // namespace

// The key behind a proxy is the one of the user at the exit, and says which road it is. Three roads: a SOCKS proxy that is sent an address (the
// record is the one of the socket), a SOCKS proxy that is sent the name and an HTTP proxy (the record is the one of the session's lookup).
TEST(StealthCoalescing, TheKeyIsTheOneWithNoProxyAndSaysTheRoad)
{
  PrefGuard roads("network.trr.stealth.roads", "4=socks5,name,address,v4;5=socks5,name,v4;6=http,name,v4;7=http,name,address,v4"_ns);
  nsCOMPtr<nsIDNSAddrRecord> ofTheSite, ofTheProxy;
  OnTheSocketThread([&] {
    ofTheSite = RecordOf("203.0.113.7");
    ofTheProxy = RecordOf("198.51.100.9");
  });
  PrefGuard known("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  struct Case {
    const char* mWhat;
    nsProxyInfo* mProxy;
    uint32_t mContext;
    nsIDNSAddrRecord* mSocket;  // the record of the socket, null where it resolved nothing
  };
  const Case cases[] = {
      {"SOCKS that is sent an address", k.Proxy("socks"), 4, ofTheSite},
      {"SOCKS that is sent the name", k.Proxy("socks", "gw.test", kSendsTheName), 5, nullptr},
      {"an HTTP proxy that is sent the name", k.Proxy("http"), 6, ofTheProxy},
      {"an HTTP proxy that is sent an address", k.Proxy("http"), 7, ofTheProxy},
  };
  OnTheSocketThread([&] {
    for (const Case& c : cases) {
      Entry entry(k.ConnInContext(c.mProxy, "origin.test", c.mContext), c.mSocket);
      ASSERT_TRUE(entry.mMade) << c.mWhat;
      const nsCString home = TextWithNoProxy(k, "origin.test", c.mContext, "203.0.113.7");
      EXPECT_TRUE(StringBeginsWith(entry.Key(), home)) << c.mWhat << ": " << entry.Key().get();
      EXPECT_NE(entry.Key().Find("gw.test:8080"_ns), kNotFound) << c.mWhat << ": the road is not in the key";
      EXPECT_EQ(entry.mEnt->mCoalescingKeys[0].mHash, HashString(entry.Key())) << c.mWhat;
      ASSERT_EQ(entry.mEnt->mAddresses.Length(), 1u) << c.mWhat;
      EXPECT_STREQ(entry.mEnt->mAddresses[0].ToString().get(), "203.0.113.7") << c.mWhat;
    }
  });
}

// The record of the socket behind an HTTP proxy is the one of the PROXY. It is never a key: neither where the site is known, nor where it is not.
TEST(StealthCoalescing, TheAddressOfTheProxyIsNeverAKey)
{
  PrefGuard roads("network.trr.stealth.roads", "6=http,name,v4"_ns);
  Kit k;
  nsProxyInfo* proxy = k.Proxy("http");
  nsCOMPtr<nsIDNSAddrRecord> ofTheProxy;
  OnTheSocketThread([&] {
    ofTheProxy = RecordOf("198.51.100.9");
    Entry unknown(k.ConnInContext(proxy, "nobody-asked-for-this.test", 6), ofTheProxy);
    EXPECT_FALSE(unknown.mMade);
    EXPECT_TRUE(unknown.mEnt->mCoalescingKeys.IsEmpty());
    EXPECT_TRUE(unknown.mEnt->mAddresses.IsEmpty());
  });
  PrefGuard known("network.dns.forceResolve", "203.0.113.7"_ns);
  OnTheSocketThread([&] {
    Entry entry(k.ConnInContext(proxy, "origin.test", 6), ofTheProxy);
    ASSERT_TRUE(entry.mMade);
    EXPECT_TRUE(StringBeginsWith(entry.Key(), "203.0.113.7"_ns)) << entry.Key().get();
    ASSERT_EQ(entry.mEnt->mAddresses.Length(), 1u);
    EXPECT_STREQ(entry.mEnt->mAddresses[0].ToString().get(), "203.0.113.7");
  });
}

// Two names at one address, on one road: a key in common, as with no proxy. It is what lets the second name travel on the connection of the first.
TEST(StealthCoalescing, TwoNamesAtOneAddressMeetOnOneRoad)
{
  PrefGuard roads("network.trr.stealth.roads", "5=socks5,name,v4;6=http,name,address,v4"_ns);
  PrefGuard known("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  nsProxyInfo* socks = k.Proxy("socks", "gw.test", kSendsTheName);
  nsProxyInfo* http = k.Proxy("http");
  OnTheSocketThread([&] {
    EXPECT_TRUE(HaveAKeyInCommon(Entry(k.ConnInContext(socks, "one.test", 5), nullptr), Entry(k.ConnInContext(socks, "two.test", 5), nullptr)));
    EXPECT_TRUE(HaveAKeyInCommon(Entry(k.ConnInContext(http, "one.test", 6), nullptr), Entry(k.ConnInContext(http, "two.test", 6), nullptr)));
  });
}

// Two sessions are two people: the same site, at the same address, through the same proxy, and never one connection.
TEST(StealthCoalescing, TwoSessionsNeverMeet)
{
  PrefGuard roads("network.trr.stealth.roads", "*=socks5,name,v4"_ns);
  PrefGuard known("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  nsProxyInfo* proxy = k.Proxy("socks", "gw.test", kSendsTheName);
  OnTheSocketThread([&] {
    Entry one(k.ConnInContext(proxy, "origin.test", 5), nullptr);
    Entry same(k.ConnInContext(proxy, "origin.test", 5), nullptr);
    Entry other(k.ConnInContext(proxy, "origin.test", 6), nullptr);
    ASSERT_TRUE(one.mMade && same.mMade && other.mMade);
    EXPECT_TRUE(HaveAKeyInCommon(one, same)) << "the control: one session meets itself";
    EXPECT_FALSE(HaveAKeyInCommon(one, other));
  });
}

// One context, one site, one address: the connection of a host excluded from the proxy leaves from this machine, the other from the exit.
TEST(StealthCoalescing, AHostExcludedFromTheProxyNeverMeetsOneThroughIt)
{
  PrefGuard roads("network.trr.stealth.roads", "5=socks5,name,v4;6=http,name,address,v4"_ns);
  PrefGuard known("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  nsProxyInfo* socks = k.Proxy("socks", "gw.test", kSendsTheName);
  nsProxyInfo* http = k.Proxy("http");
  OnTheSocketThread([&] {
    nsCOMPtr<nsIDNSAddrRecord> site = RecordOf("203.0.113.7");
    for (uint32_t context : {5u, 6u}) {
      Entry excluded(k.ConnInContext(nullptr, "origin.test", context), site);
      Entry through(k.ConnInContext(context == 5 ? socks : http, "origin.test", context), nullptr);
      ASSERT_TRUE(excluded.mMade && through.mMade);
      EXPECT_TRUE(StringBeginsWith(through.Key(), excluded.Key())) << "the control: Mozilla's text is the same for both";
      EXPECT_FALSE(HaveAKeyInCommon(excluded, through));
    }
  });
}

// One context and two proxies: two exits. Each pair differs by one thing only.
TEST(StealthCoalescing, TwoProxiesOfOneContextNeverMeet)
{
  PrefGuard roads("network.trr.stealth.roads", "5=http,name,address,v4"_ns);
  PrefGuard known("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  const ProxySpec http{"http", "gw.test", 8080, "", "", "credentials-1"};
  const ProxySpec socks{"socks", "gw.test", 8080, "user", "secret", ""};
  const struct {
    const char* mWhat;
    ProxySpec mOne;
    ProxySpec mOther;
  } cases[] = {
      {"the host", http, {"http", "gw2.test", 8080, "", "", "credentials-1"}},
      {"the port", http, {"http", "gw.test", 8081, "", "", "credentials-1"}},
      {"the credentials of an HTTP proxy", http, {"http", "gw.test", 8080, "", "", "credentials-2"}},
      {"the kind", http, {"socks", "gw.test", 8080, "", "", "credentials-1"}},
      {"the user", socks, {"socks", "gw.test", 8080, "user-session-2", "secret", ""}},
      {"the password", socks, {"socks", "gw.test", 8080, "user", "secret-2", ""}},
  };
  // The proxy service lives on the main thread, so the proxies are made here.
  nsTArray<RefPtr<nsProxyInfo>> ones, others;
  for (const auto& c : cases) {
    ones.AppendElement(MakeProxy(c.mOne, 0));
    others.AppendElement(MakeProxy(c.mOther, 0));
  }
  OnTheSocketThread([&] {
    nsCOMPtr<nsIDNSAddrRecord> site = RecordOf("203.0.113.7");
    const nsCString home = TextWithNoProxy(k, "origin.test", 5, "203.0.113.7");
    size_t next = 0;
    for (const auto& c : cases) {
      Entry one(k.ConnInContext(ones[next], "origin.test", 5), site);
      Entry same(k.ConnInContext(ones[next], "origin.test", 5), site);
      ASSERT_TRUE(one.mMade && same.mMade) << c.mWhat;
      EXPECT_TRUE(HaveAKeyInCommon(one, same)) << c.mWhat << ": the control: one proxy meets itself";
      EXPECT_EQ(one.Key().Find("secret"_ns), kNotFound) << c.mWhat << ": the password is written in the key";
      Entry other(k.ConnInContext(others[next++], "origin.test", 5), site);
      ASSERT_TRUE(other.mMade) << c.mWhat;
      EXPECT_TRUE(StringBeginsWith(one.Key(), home) && StringBeginsWith(other.Key(), home)) << c.mWhat << ": the control";
      EXPECT_FALSE(HaveAKeyInCommon(one, other)) << "two proxies that differ by " << c.mWhat;
    }
  });
}

// Where the address is not known there is no key: the DoH gave no answer (the cache has nothing), or the road resolves nothing (doh-none).
TEST(StealthCoalescing, WithNoAddressThereIsNoKey)
{
  Kit k;
  nsProxyInfo* socks = k.Proxy("socks", "gw.test", kSendsTheName);
  {
    PrefGuard roads("network.trr.stealth.roads", "5=socks5,name,v4"_ns);
    OnTheSocketThread([&] {
      Entry mute(k.ConnInContext(socks, "the-doh-never-answered.test", 5), nullptr);
      EXPECT_FALSE(mute.mMade);
      EXPECT_TRUE(mute.mEnt->mCoalescingKeys.IsEmpty());
    });
  }
  PrefGuard roads("network.trr.stealth.roads", "5=socks5,name,v4,doh-none;6=socks5,name,v4"_ns);
  PrefGuard known("network.dns.forceResolve", "203.0.113.7"_ns);
  OnTheSocketThread([&] {
    EXPECT_FALSE(Entry(k.ConnInContext(socks, "origin.test", 5), nullptr).mMade) << "a road that resolves nothing";
    EXPECT_TRUE(Entry(k.ConnInContext(socks, "origin.test", 6), nullptr).mMade) << "the control: the same road with its DoH";
  });
}

// The first HTTP/2 session behind an HTTPS or a MASQUE proxy is the one with the proxy, and it is reported under the entry of the site: no key. The
// connection of the DoH server is no page's: no key. Plain http:// has none, as with no proxy.
TEST(StealthCoalescing, AnHttpsProxyTheDoHServerAndPlainTextHaveNoKey)
{
  PrefGuard roads("network.trr.stealth.roads", "*=http,name,address,v4"_ns);
  PrefGuard known("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  nsProxyInfo* http = k.Proxy("http");
  nsProxyInfo* https = k.Proxy("https");
  nsProxyInfo* masque = k.Masque();
  OnTheSocketThread([&] {
    EXPECT_FALSE(Entry(k.ConnInContext(https, "origin.test", 5), nullptr).mMade) << "an HTTPS proxy";
    EXPECT_FALSE(Entry(k.ConnInContext(masque, "origin.test", 5), nullptr).mMade) << "a MASQUE proxy";
    EXPECT_FALSE(Entry(k.TrrServerInContext(http, "doh.test", 5), nullptr).mMade) << "the DoH server";
    EXPECT_FALSE(Entry(k.ConnInContext(http, "origin.test", 5, /* aTls */ false), nullptr).mMade) << "plain text";
    EXPECT_TRUE(Entry(k.ConnInContext(http, "origin.test", 5), nullptr).mMade) << "the control: a tunnel of an HTTP proxy";
  });
}

// An entry that has its keys keeps them, and an entry that must not speak HTTP/2 has none: both as with no proxy.
TEST(StealthCoalescing, TheKeysAreMadeOnceAndOnlyForHttp2)
{
  PrefGuard roads("network.trr.stealth.roads", "5=socks5,name,address,v4"_ns);
  Kit k;
  nsProxyInfo* proxy = k.Proxy("socks");
  OnTheSocketThread([&] {
    nsCOMPtr<nsIDNSAddrRecord> first = RecordOf("203.0.113.7");
    nsCOMPtr<nsIDNSAddrRecord> later = RecordOf("203.0.113.9");
    Entry entry(k.ConnInContext(proxy, "origin.test", 5), first);
    ASSERT_TRUE(entry.mMade);
    const nsCString before = entry.Key();
    EXPECT_FALSE(entry.mEnt->MaybeProcessCoalescingKeys(later));
    EXPECT_TRUE(entry.Key().Equals(before));

    nsTHashSet<ConnectionEntry*> queue;
    RefPtr<ConnectionEntry> noHttp2 = new ConnectionEntry(k.ConnInContext(proxy, "origin.test", 5), queue);
    noHttp2->DisallowHttp2();
    EXPECT_FALSE(noHttp2->MaybeProcessCoalescingKeys(first));
    EXPECT_TRUE(noHttp2->mCoalescingKeys.IsEmpty());
  });
}

// With Happy Eyeballs behind the SOCKS5 proxy of the session the attempt hands the entry the addresses it resolved, in the other signature of
// Mozilla's function: without the hook there it gives up on the proxy. The same call on a connection without Happy Eyeballs has the addresses of a
// socket, the PROXY's behind an HTTP one: never a key.
TEST(StealthCoalescing, TheAddressesOfAHappyEyeballsAttemptMakeTheKeyAndThoseOfASocketDoNot)
{
  PrefGuard roads("network.trr.stealth.roads", "4=socks5,name,address,v4;7=http,name,address,v4"_ns);
  Kit k;
  nsProxyInfo* socks = k.Proxy("socks");
  nsProxyInfo* http = k.Proxy("http");
  OnTheSocketThread([&] {
    nsTArray<NetAddr> site, ofTheProxy;
    ASSERT_TRUE(NS_SUCCEEDED(site.AppendElement()->InitFromString("203.0.113.7"_ns)));
    ASSERT_TRUE(NS_SUCCEEDED(ofTheProxy.AppendElement()->InitFromString("198.51.100.9"_ns)));
    auto withHappyEyeballs = [&](nsProxyInfo* aProxy, uint32_t aContext) {
      RefPtr<nsHttpConnectionInfo> ci = k.ConnInContext(aProxy, "origin.test", aContext);
      return RefPtr<nsHttpConnectionInfo>(ci->Mutate().SetHappyEyeballsEnabled(true).Finalize());
    };
    nsTHashSet<ConnectionEntry*> queue;

    RefPtr<nsHttpConnectionInfo> proxiedInfo = withHappyEyeballs(socks, 4);
    RefPtr<ConnectionEntry> attempt = new ConnectionEntry(proxiedInfo, queue);
    ASSERT_TRUE(attempt->MaybeProcessCoalescingKeys(site, false));
    ASSERT_EQ(attempt->mCoalescingKeys.Length(), 1u);
    RefPtr<nsHttpConnectionInfo> directInfo = withHappyEyeballs(nullptr, 4);
    RefPtr<ConnectionEntry> direct = new ConnectionEntry(directInfo, queue);
    ASSERT_TRUE(direct->MaybeProcessCoalescingKeys(site, false));
    const nsCString& home = direct->mCoalescingKeys[0].mString;
    const nsCString& key = attempt->mCoalescingKeys[0].mString;
    EXPECT_TRUE(StringBeginsWith(key, home)) << key.get();
    EXPECT_NE(key.Find("gw.test:8080"_ns), kNotFound) << "the road is not in the key";
    EXPECT_FALSE(key.Equals(home)) << "a host excluded from the proxy would meet one through it";
    ASSERT_EQ(attempt->mAddresses.Length(), 1u);
    EXPECT_STREQ(attempt->mAddresses[0].ToString().get(), "203.0.113.7");

    RefPtr<ConnectionEntry> socket = new ConnectionEntry(k.ConnInContext(http, "origin.test", 7), queue);
    EXPECT_FALSE(socket->MaybeProcessCoalescingKeys(ofTheProxy, false));
    EXPECT_TRUE(socket->mCoalescingKeys.IsEmpty());
    EXPECT_TRUE(socket->mAddresses.IsEmpty());
  });
}

// With the engine off Mozilla's behaviour holds: a proxy the session declared no road for has no key, whatever the socket resolved. The same
// connections have one as soon as their context has a road, and a host left out of the proxy keeps the key Mozilla gives it in both cases.
TEST(StealthCoalescing, AProxyWithNoDeclaredRoadHasNoKey)
{
  PrefGuard known("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  nsProxyInfo* sentAddresses = k.Proxy("socks");
  nsProxyInfo* sentTheName = k.Proxy("socks", "gw.test", kSendsTheName);
  auto made = [&](nsProxyInfo* aProxy, uint32_t aContext) {
    bool keyed = false;
    OnTheSocketThread([&] {
      nsCOMPtr<nsIDNSAddrRecord> site = RecordOf("203.0.113.7");
      keyed = Entry(k.ConnInContext(aProxy, "origin.test", aContext), site).mMade;
    });
    return keyed;
  };
  {
    // The engine off: nothing declared.
    PrefGuard roads("network.trr.stealth.roads", ""_ns);
    EXPECT_FALSE(made(sentAddresses, 5));
    EXPECT_FALSE(made(sentTheName, 5));
    EXPECT_TRUE(made(nullptr, 5)) << "no proxy: Mozilla's key";
  }
  PrefGuard roads("network.trr.stealth.roads", "5=socks5,name,address,v4"_ns);
  EXPECT_FALSE(made(sentAddresses, 9)) << "a context the session declared no road for";
  EXPECT_TRUE(made(sentAddresses, 5)) << "the control: the engine on";
  EXPECT_TRUE(made(sentTheName, 5)) << "the control: the engine on";
}
