/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The mode Mozilla reads for a request of the session. The global mode stays 0 (MODE_NATIVEONLY); inside the scope of a request that
// goes to the DoH of the session (a context with a proxy entry in network.trr.stealth.roads), nsDNSService::GetCurrentTrrMode and the timeout of
// TRRService::GetRequestTimeout answer as a retail Firefox in TRR mode 3 does. The suite is TestStealthRequestTRRMode, which the
// candidate's gtest filter runs. The tests use the scope and Mozilla's public API only, never a line of a hook.

#include "StealthRequestTRRMode.h"
#include "StealthTRRWarm.h"
#include "TRRService.h"
#include "gtest/gtest.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/StaticPrefs_network.h"
#include "mozilla/gtest/MozAssertions.h"
#include "nsCOMPtr.h"
#include "nsContentUtils.h"
#include "nsHostRecord.h"
#include "nsHostResolver.h"
#include "nsIChannel.h"
#include "nsIContentPolicy.h"
#include "nsIDNSService.h"
#include "nsILoadInfo.h"
#include "nsIRequest.h"
#include "nsIURI.h"
#include "nsNetCID.h"
#include "nsNetUtil.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"
#include "prnetdb.h"

using namespace mozilla::net;
using mozilla::OriginAttributes;
using mozilla::Preferences;

namespace {

// An unsigned pref put back as it was.
class PrefRestorer {
 public:
  explicit PrefRestorer(const char* aName)
      : mName(aName), mHadUserValue(Preferences::HasUserValue(aName)), mOld(Preferences::GetUint(aName)) {}
  ~PrefRestorer() {
    if (mHadUserValue) {
      Preferences::SetUint(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  const bool mHadUserValue;
  const uint32_t mOld;
};

// A boolean pref put back as it was.
class BoolPrefRestorer {
 public:
  explicit BoolPrefRestorer(const char* aName)
      : mName(aName), mHadUserValue(Preferences::HasUserValue(aName)), mOld(Preferences::GetBool(aName)) {}
  ~BoolPrefRestorer() {
    if (mHadUserValue) {
      Preferences::SetBool(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  const bool mHadUserValue;
  const bool mOld;
};

// A string pref put back as it was.
class CStringPrefRestorer {
 public:
  explicit CStringPrefRestorer(const char* aName) : mName(aName), mHadValue(NS_SUCCEEDED(Preferences::GetCString(aName, mOld))) {}
  ~CStringPrefRestorer() {
    if (mHadValue) {
      Preferences::SetCString(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  nsAutoCString mOld;
  const bool mHadValue;
};

// The resolver of a test, shut down however the test ends.
struct ResolverShutDownAtTheEnd {
  RefPtr<nsHostResolver> mResolver;
  ~ResolverShutDownAtTheEnd() {
    if (mResolver) {
      mResolver->Shutdown();
    }
  }
};

constexpr uint32_t kSessionContext = 7;
constexpr uint32_t kOtherContext = 3;

// The DNS service creates the TRR service when it starts, and the hooks read that service.
nsCOMPtr<nsIDNSService> StartTheDNSServiceWithItsTRRService() {
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  EXPECT_TRUE(dns) << "no DNS service";
  EXPECT_TRUE(TRRService::Get()) << "the DNS service did not create the TRR service";
  return dns;
}

uint32_t ModeOf(nsIDNSService* aDns) {
  nsIDNSService::ResolverMode mode = nsIDNSService::MODE_RESERVED4;
  EXPECT_NS_SUCCEEDED(aDns->GetCurrentTrrMode(&mode));
  return static_cast<uint32_t>(mode);
}

// The premise of every assertion on a mode: the global mode is MODE_NATIVEONLY, so a mode other than it comes from the request.
bool TheGlobalModeIsNative(nsIDNSService* aDns) {
  const bool native = ModeOf(aDns) == static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY);
  EXPECT_TRUE(native) << "the global mode is not MODE_NATIVEONLY";
  return native;
}

// A channel of a browser context, as the HTTP channel of a page of that context is for the code that reads its network state.
already_AddRefed<nsIChannel> ChannelOfContext(uint32_t aUserContextId) {
  nsCOMPtr<nsIURI> uri;
  EXPECT_NS_SUCCEEDED(NS_NewURI(getter_AddRefs(uri), "http://a.test/"_ns));
  nsCOMPtr<nsIChannel> channel;
  EXPECT_NS_SUCCEEDED(NS_NewChannel(getter_AddRefs(channel), uri, nsContentUtils::GetSystemPrincipal(),
                                    nsILoadInfo::SEC_ALLOW_CROSS_ORIGIN_SEC_CONTEXT_IS_NULL, nsIContentPolicy::TYPE_OTHER));
  if (!channel) {
    return nullptr;
  }
  OriginAttributes attrs;
  attrs.mUserContextId = aUserContextId;
  nsCOMPtr<nsILoadInfo> loadInfo = channel->LoadInfo();
  EXPECT_NS_SUCCEEDED(loadInfo->SetOriginAttributes(attrs));
  return channel.forget();
}

// The record of a TRR-only lookup of a context, with no lookup made.
already_AddRefed<nsHostRecord> RecordOfContext(nsHostResolver* aResolver, uint32_t aUserContextId) {
  OriginAttributes attrs;
  attrs.mUserContextId = aUserContextId;
  nsAutoCString suffix;
  attrs.CreateSuffix(suffix);
  nsHostRecord* record = nullptr;
  EXPECT_NS_SUCCEEDED(aResolver->GetHostRecord("a.test"_ns, ""_ns, nsIDNSService::RESOLVE_TYPE_DEFAULT,
                                               nsIDNSService::GetFlagsFromTRRMode(nsIRequest::TRR_ONLY_MODE), PR_AF_UNSPEC,
                                               false, suffix, &record));
  return already_AddRefed<nsHostRecord>(record);
}

}  // namespace

// A channel of the context of the session, in its scope, reads the mode of a retail Firefox in TRR mode 3 from the DNS service, and the
// global mode is back after the scope. Without the hook of nsDNSService::GetCurrentTrrMode the DNS service answers the global mode
// inside the scope and the first assertion fails.
TEST(TestStealthRequestTRRMode, AChannelOfTheSessionReadsTheModeTRROnlyInsideItsScopeAndTheGlobalModeAfter)
{
  CStringPrefRestorer proxied("network.trr.stealth.roads");
  PrefRestorer globalMode("network.trr.mode");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY)), NS_OK);
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get());
  ASSERT_TRUE(TheGlobalModeIsNative(dns));
  nsCOMPtr<nsIChannel> channel = ChannelOfContext(kSessionContext);
  ASSERT_TRUE(channel);

  {
    StealthRequestTRRModeScope scope(channel.get());
    EXPECT_EQ(ModeOf(dns), static_cast<uint32_t>(nsIDNSService::MODE_TRRONLY))
        << "inside the scope of a channel of the session the DNS service does not answer MODE_TRRONLY";
  }
  EXPECT_EQ(ModeOf(dns), static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY)) << "the mode of the scope outlived it";
}

// The negative control of the first: a channel of a context that has no proxy is not the session's, and inside its scope the DNS
// service answers the global mode. A decision that put every channel in the session would fail here.
TEST(TestStealthRequestTRRMode, AChannelOfAContextWithoutAProxyReadsTheGlobalModeInsideItsScope)
{
  CStringPrefRestorer proxied("network.trr.stealth.roads");
  PrefRestorer globalMode("network.trr.mode");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY)), NS_OK);
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get());
  ASSERT_TRUE(TheGlobalModeIsNative(dns));
  nsCOMPtr<nsIChannel> channel = ChannelOfContext(kOtherContext);
  ASSERT_TRUE(channel);

  StealthRequestTRRModeScope scope(channel.get());
  EXPECT_EQ(ModeOf(dns), static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY))
      << "a channel of a context without a proxy read a mode other than the global one";
}

// Scopes nest and the innermost decides: a channel of a context without a proxy opened inside the scope of the session reads the
// global mode, the session's mode is back when the inner scope closes, and the global mode when both have. Without the hook the outer
// assertion fails (the DNS service answers the global mode inside the scope of the session); a scope that did not restore what it
// found would fail the middle one.
TEST(TestStealthRequestTRRMode, NestedScopesGiveTheModeOfTheInnermostAndTheOuterOneIsBackWhenItCloses)
{
  CStringPrefRestorer proxied("network.trr.stealth.roads");
  PrefRestorer globalMode("network.trr.mode");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY)), NS_OK);
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get());
  ASSERT_TRUE(TheGlobalModeIsNative(dns));
  nsCOMPtr<nsIChannel> session = ChannelOfContext(kSessionContext);
  nsCOMPtr<nsIChannel> other = ChannelOfContext(kOtherContext);
  ASSERT_TRUE(session);
  ASSERT_TRUE(other);

  {
    StealthRequestTRRModeScope outer(session.get());
    EXPECT_EQ(ModeOf(dns), static_cast<uint32_t>(nsIDNSService::MODE_TRRONLY)) << "the outer scope is the session's";
    {
      StealthRequestTRRModeScope inner(other.get());
      EXPECT_EQ(ModeOf(dns), static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY))
          << "the inner scope is not the session's and it decides";
    }
    EXPECT_EQ(ModeOf(dns), static_cast<uint32_t>(nsIDNSService::MODE_TRRONLY)) << "the outer scope did not come back";
  }
  EXPECT_EQ(ModeOf(dns), static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY)) << "the mode of the scopes outlived them";
}

// A-4: the DoH request of a lookup of the session takes the timeout of the mode TRR_ONLY (network.trr.request_timeout_mode_trronly_ms),
// as in a retail Firefox in mode 3, while the global mode is 0 and the strict native fallback is off. Without the hook of
// TRRService::GetRequestTimeout the service reads its global mode and answers network.trr.request_timeout_ms (1111) instead of 2222.
TEST(TestStealthRequestTRRMode, TheTimeoutOfTheDoHRequestOfARecordOfTheSessionIsTheOneOfTheModeTRROnly)
{
  CStringPrefRestorer proxied("network.trr.stealth.roads");
  PrefRestorer globalMode("network.trr.mode");
  PrefRestorer timeout("network.trr.request_timeout_ms");
  PrefRestorer timeoutTRROnly("network.trr.request_timeout_mode_trronly_ms");
  BoolPrefRestorer strict("network.trr.strict_native_fallback");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY)), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.request_timeout_ms", 1111), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.request_timeout_mode_trronly_ms", 2222), NS_OK);
  ASSERT_EQ(Preferences::SetBool("network.trr.strict_native_fallback", false), NS_OK);
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  TRRService* service = TRRService::Get();
  ASSERT_TRUE(service);
  ASSERT_TRUE(TheGlobalModeIsNative(dns));

  ResolverShutDownAtTheEnd fixture;
  ASSERT_NS_SUCCEEDED(nsHostResolver::Create(getter_AddRefs(fixture.mResolver)));
  RefPtr<nsHostRecord> record = RecordOfContext(fixture.mResolver, kSessionContext);
  ASSERT_TRUE(record);

  {
    StealthRequestTRRModeScope scope(record.get());
    EXPECT_EQ(service->GetRequestTimeout(), 2222u)
        << "the DoH request of a record of the session does not take the timeout of the mode TRR_ONLY";
  }
  EXPECT_EQ(service->GetRequestTimeout(), 1111u) << "the timeout of the scope outlived it";
}

// The negative control of the fourth: a TRR_ONLY record of a context that is not the session's (a request of Mozilla's own code that
// asks for TRR_ONLY), a null record and no scope at all all get the timeout of the global mode, 1111. A decision that read the flags
// of the record and not the context would give 2222 for the first.
TEST(TestStealthRequestTRRMode, ARecordThatIsNotTheSessionsAndNoScopeKeepTheTimeoutOfTheGlobalMode)
{
  CStringPrefRestorer proxied("network.trr.stealth.roads");
  PrefRestorer globalMode("network.trr.mode");
  PrefRestorer timeout("network.trr.request_timeout_ms");
  PrefRestorer timeoutTRROnly("network.trr.request_timeout_mode_trronly_ms");
  BoolPrefRestorer strict("network.trr.strict_native_fallback");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_NATIVEONLY)), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.request_timeout_ms", 1111), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.request_timeout_mode_trronly_ms", 2222), NS_OK);
  ASSERT_EQ(Preferences::SetBool("network.trr.strict_native_fallback", false), NS_OK);
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  TRRService* service = TRRService::Get();
  ASSERT_TRUE(service);
  ASSERT_TRUE(TheGlobalModeIsNative(dns));

  ResolverShutDownAtTheEnd fixture;
  ASSERT_NS_SUCCEEDED(nsHostResolver::Create(getter_AddRefs(fixture.mResolver)));
  RefPtr<nsHostRecord> other = RecordOfContext(fixture.mResolver, kOtherContext);
  ASSERT_TRUE(other);

  {
    StealthRequestTRRModeScope scope(other.get());
    EXPECT_EQ(service->GetRequestTimeout(), 1111u) << "a TRR_ONLY record of a context without a proxy took the TRR_ONLY timeout";
  }
  {
    StealthRequestTRRModeScope scope(static_cast<nsHostRecord*>(nullptr));
    EXPECT_EQ(service->GetRequestTimeout(), 1111u) << "a null record took the TRR_ONLY timeout";
  }
  EXPECT_EQ(service->GetRequestTimeout(), 1111u) << "with no scope the timeout is not the global one";
}

// The hosts file of the machine and the road of a lookup. The names of the file are put in the list as TRRService::ReadEtcHostsFile
// puts them. A lookup of a road with a proxy asks for TRR only, and its name goes to the proxy: the file does not count for it. Every
// other lookup follows Mozilla's rule, also when the user set the global mode to TRR only.
TEST(TestStealthRequestTRRMode, ANameOfTheHostsFileIsNotExcludedForALookupOfARoadWithAProxy)
{
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get());
  StealthTRRWarmAccess::AddHostsName(TRRService::Get(), "proxied.hosts-entry.test"_ns);
  EXPECT_FALSE(TRRService::Get()->IsExcludedFromTRR("proxied.hosts-entry.test"_ns, nsIRequest::TRR_ONLY_MODE));
  EXPECT_FALSE(TRRService::Get()->IsExcludedFromTRR("under.proxied.hosts-entry.test"_ns, nsIRequest::TRR_ONLY_MODE));
}

TEST(TestStealthRequestTRRMode, ANameOfTheHostsFileIsExcludedForADirectLookup)
{
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get());
  EXPECT_TRUE(mozilla::StaticPrefs::network_trr_exclude_etc_hosts()) << "the hosts file of the machine is not read";
  StealthTRRWarmAccess::AddHostsName(TRRService::Get(), "direct.hosts-entry.test"_ns);
  EXPECT_TRUE(TRRService::Get()->IsExcludedFromTRR("direct.hosts-entry.test"_ns, nsIRequest::TRR_DISABLED_MODE));
  EXPECT_TRUE(TRRService::Get()->IsExcludedFromTRR("direct.hosts-entry.test"_ns, nsIRequest::TRR_DEFAULT_MODE));
}

TEST(TestStealthRequestTRRMode, ANameOfTheHostsFileIsExcludedWhenTheUserSetTheGlobalModeToTrrOnly)
{
  PrefRestorer globalMode("network.trr.mode");
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get());
  ASSERT_EQ(Preferences::SetUint("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_TRRONLY)), NS_OK);
  ASSERT_EQ(ModeOf(dns), static_cast<uint32_t>(nsIDNSService::MODE_TRRONLY));
  StealthTRRWarmAccess::AddHostsName(TRRService::Get(), "user-mode.hosts-entry.test"_ns);
  EXPECT_TRUE(TRRService::Get()->IsExcludedFromTRR("user-mode.hosts-entry.test"_ns, nsIRequest::TRR_DEFAULT_MODE));
}
