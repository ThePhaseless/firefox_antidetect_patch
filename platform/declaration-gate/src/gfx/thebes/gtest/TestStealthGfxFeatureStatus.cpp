/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The graphics feature decisions from the declaration
// (gfx/thebes/StealthGfxFeatureStatus.cpp). The two declarations are the
// measured retail ones in StealthTestDeclarations.h, shared with the tests that
// turn the engine on and reach the compositor.

#include "GfxInfoBase.h"
#include "StealthDeclarationGate.h"
#include "StealthGfxFeatureStatus.h"
#include "StealthTestDeclarations.h"
#include "gtest/gtest.h"
#include "mozilla/Components.h"
#include "mozilla/Preferences.h"
#include "mozilla/ScopeExit.h"
#include "nsIGfxInfo.h"
#include "nsIObserver.h"

#ifdef MOZ_WIDGET_GTK
#  include "mozilla/GfxInfo.h"
#endif

using namespace mozilla;
using namespace mozilla::gfx;
using mozilla::stealth_test::kRtx3060;
using mozilla::stealth_test::kUhd620;

namespace {

constexpr char kSeedPref[] = "zoom.stealth.fpp.hw_seed";
constexpr char kDeclPref[] = "zoom.stealth.gfx.feature_status";

bool Parses(const nsACString& aDecl) {
  StealthGfxFeatureTable table;
  nsAutoCString error;
  return StealthParseGfxFeatureStatus(aDecl, table, error);
}

nsCString Replaced(const char* aFrom, const char* aTo) {
  nsCString decl(kUhd620);
  decl.ReplaceSubstring(aFrom, aTo);
  return decl;
}

// The engine on, declaring aDecl; everything back as it was at the end.
class Declared {
 public:
  explicit Declared(const char* aDecl) {
    Preferences::SetInt(kSeedPref, 7);
    Preferences::SetCString(kDeclPref, nsDependentCString(aDecl));
    StealthResetGfxFeatureStatusForTesting();
  }
  ~Declared() {
    Preferences::ClearUser(kSeedPref);
    Preferences::ClearUser(kDeclPref);
    StealthResetGfxFeatureStatusForTesting();
  }
};

bool LiveFeature(int32_t aId) {
  return !widget::GfxInfoBase::IsFeatureRetired(aId);
}

}  // namespace

TEST(StealthGfxFeatureStatus, TheMeasuredRetailDeclarationsParse)
{
  StealthGfxFeatureTable table;
  nsAutoCString error;
  ASSERT_TRUE(StealthParseGfxFeatureStatus(nsDependentCString(kUhd620), table,
                                           error))
  << error.get();
  ASSERT_TRUE(table[nsIGfxInfo::FEATURE_WEBGL_OPENGL]);
  EXPECT_EQ(table[nsIGfxInfo::FEATURE_WEBGL_OPENGL]->mStatus,
            int32_t(nsIGfxInfo::FEATURE_DISCOURAGED));
  EXPECT_TRUE(table[nsIGfxInfo::FEATURE_WEBGL_OPENGL]->mFailureId.EqualsLiteral(
      "WEBGL_NATIVE_GL_OLD_INTEL"));
  ASSERT_TRUE(StealthParseGfxFeatureStatus(nsDependentCString(kRtx3060),
                                           table, error))
  << error.get();
  // Zero-copy video is an allowlist feature: retail answers ALLOW_ALWAYS, and
  // its consumers need exactly that.
  ASSERT_TRUE(table[nsIGfxInfo::FEATURE_HW_DECODED_VIDEO_ZERO_COPY]);
  EXPECT_EQ(table[nsIGfxInfo::FEATURE_HW_DECODED_VIDEO_ZERO_COPY]->mStatus,
            int32_t(nsIGfxInfo::FEATURE_ALLOW_ALWAYS));
}

TEST(StealthGfxFeatureStatus, EveryBrokenRuleIsRefused)
{
  const nsCString broken[] = {
      ""_ns,
      // A live feature missing.
      Replaced(",WEBGL2|1,", ","),
      // Declared twice.
      Replaced(",WEBGL2|1,", ",WEBGL2|1,WEBGL2|1,"),
      // Unknown, retired, a blocklist wildcard.
      Replaced(",WEBGL2|1,", ",WEBGL2|1,NOT_A_FEATURE|1,"),
      Replaced(",WEBGL2|1,", ",WEBGL2|1,WEBGL_MSAA|1,"),
      Replaced(",WEBGL2|1,", ",WEBGL2|1,ALL|1,"),
      // Statuses retail never gives: INVALID, UNKNOWN, past the last, text.
      Replaced(",WEBGL2|1,", ",WEBGL2|0,"),
      Replaced(",WEBGL2|1,", ",WEBGL2|2,"),
      Replaced(",WEBGL2|1,", ",WEBGL2|12|FEATURE_FAILURE_X,"),
      Replaced(",WEBGL2|1,", ",WEBGL2|ok,"),
      // OK with a failure id, a block without one.
      Replaced(",WEBGL2|1,", ",WEBGL2|1|FEATURE_FAILURE_X,"),
      Replaced(",WEBGL2|1,", ",WEBGL2|4,"),
      // ALLOW_* on a feature not on an allowlist, OK on one that is.
      Replaced(",WEBGL2|1,", ",WEBGL2|9|FEATURE_ROLLOUT_ALL,"),
      Replaced("HW_DECODED_VIDEO_ZERO_COPY|3|FEATURE_FAILURE_BUG_1802357",
               "HW_DECODED_VIDEO_ZERO_COPY|1"),
      // A failure id outside [A-Za-z0-9_], a space, a fourth field.
      Replaced(",WEBGL2|1,", ",WEBGL2|4|BAD-ID,"),
      Replaced(",WEBGL2|1,", ", WEBGL2|1,"),
      Replaced(",WEBGL2|1,", ",WEBGL2|4|A|B,"),
  };
  for (const auto& decl : broken) {
    EXPECT_FALSE(Parses(decl)) << decl.get();
  }
}

// On GTK the only WebGL path is native GL, which WEBGL_OPENGL gates, so it
// answers the declared WEBGL entry and nothing about the host is probed; on
// Windows it gates WGL, which retail never takes (ANGLE is the path), and
// keeps its own declared entry.
TEST(StealthGfxFeatureStatus, WebglOpenglGatesTheWebglPathOfThisPlatform)
{
  StealthGfxFeatureTable table;
  nsAutoCString error;
  ASSERT_TRUE(StealthParseGfxFeatureStatus(nsDependentCString(kUhd620), table,
                                           error));
  // The UHD 620 declares WEBGL OK and WEBGL_OPENGL discouraged: the two
  // answers differ, so which entry is asked is visible.
  ASSERT_TRUE(table[nsIGfxInfo::FEATURE_WEBGL]);
  EXPECT_EQ(table[nsIGfxInfo::FEATURE_WEBGL]->mStatus,
            int32_t(nsIGfxInfo::FEATURE_STATUS_OK));
  nsAutoCString failure;
  int32_t status = 0;
  ASSERT_TRUE(StealthAnswerGfxFeature(table, nsIGfxInfo::FEATURE_WEBGL_OPENGL,
                                      failure, &status));
#ifdef MOZ_WIDGET_GTK
  EXPECT_EQ(status, table[nsIGfxInfo::FEATURE_WEBGL]->mStatus);
  EXPECT_TRUE(failure.Equals(table[nsIGfxInfo::FEATURE_WEBGL]->mFailureId));
  EXPECT_EQ(status, int32_t(nsIGfxInfo::FEATURE_STATUS_OK));
  EXPECT_TRUE(failure.IsEmpty());
#else
  EXPECT_EQ(status, int32_t(nsIGfxInfo::FEATURE_DISCOURAGED));
  EXPECT_TRUE(failure.EqualsLiteral("WEBGL_NATIVE_GL_OLD_INTEL"));
#endif
  // Outside the live set nothing is answered: Mozilla's path keeps it.
  EXPECT_FALSE(StealthAnswerGfxFeature(table, nsIGfxInfo::FEATURE_INVALID,
                                       failure, &status));
}

// Every live feature, through the real nsIGfxInfo, answers the declared
// status. A gfx.blacklist.* pref (a persisted override, or the downloadable
// list's) no longer outranks it.
TEST(StealthGfxFeatureStatus, EveryLiveFeatureAnswersFromTheDeclaration)
{
  Declared declared(kUhd620);
  Preferences::SetInt("gfx.blacklist.webgl2",
                      nsIGfxInfo::FEATURE_BLOCKED_DEVICE);
  auto restore =
      MakeScopeExit([] { Preferences::ClearUser("gfx.blacklist.webgl2"); });
  nsCOMPtr<nsIGfxInfo> gfxInfo = components::GfxInfo::Service();
  ASSERT_TRUE(gfxInfo);

  StealthGfxFeatureTable table;
  nsAutoCString error;
  ASSERT_TRUE(StealthParseGfxFeatureStatus(nsDependentCString(kUhd620), table,
                                           error));
  for (int32_t id = nsIGfxInfo::FEATURE_START; id < nsIGfxInfo::FEATURE_COUNT;
       ++id) {
    if (!LiveFeature(id)) {
      continue;
    }
    nsAutoCString failure;
    int32_t status = nsIGfxInfo::FEATURE_STATUS_INVALID;
    ASSERT_EQ(gfxInfo->GetFeatureStatus(id, failure, &status), NS_OK) << id;
    nsAutoCString wantFailure;
    int32_t want = 0;
    ASSERT_TRUE(StealthAnswerGfxFeature(table, id, wantFailure, &want));
    EXPECT_EQ(status, want) << id;
    EXPECT_TRUE(failure.Equals(wantFailure)) << id;
  }
  nsAutoCString failure;
  int32_t status = 0;
  ASSERT_EQ(gfxInfo->GetFeatureStatus(nsIGfxInfo::FEATURE_WEBGL2, failure,
                                      &status),
            NS_OK);
  EXPECT_EQ(status, int32_t(nsIGfxInfo::FEATURE_STATUS_OK));
}

// A retired feature is refused before anything answers: Mozilla's retired
// check runs ahead of the declaration, with the engine on as with it off, and
// writes nothing. (The refusal is a debug assertion in a debug build, so the
// retired half runs on opt builds only.) A live feature answers from the
// declaration, which is the control.
TEST(StealthGfxFeatureStatus, ARetiredFeatureIsRefusedAndALiveOneAnswers)
{
  Declared declared(kUhd620);
  nsCOMPtr<nsIGfxInfo> gfxInfo = components::GfxInfo::Service();
  ASSERT_TRUE(gfxInfo);

  bool sawRetired = false;
  bool sawLive = false;
  for (int32_t id = nsIGfxInfo::FEATURE_START; id < nsIGfxInfo::FEATURE_COUNT;
       ++id) {
    nsAutoCString failure;
    failure.AssignLiteral("untouched");
    int32_t status = 12345;
    if (LiveFeature(id)) {
      sawLive = true;
      ASSERT_EQ(gfxInfo->GetFeatureStatus(id, failure, &status), NS_OK) << id;
      EXPECT_NE(status, 12345) << id;
      continue;
    }
    sawRetired = true;
#ifndef DEBUG
    EXPECT_EQ(gfxInfo->GetFeatureStatus(id, failure, &status),
              NS_ERROR_INVALID_ARG)
        << id;
    EXPECT_EQ(status, 12345) << id;
    EXPECT_TRUE(failure.EqualsLiteral("untouched")) << id;
#endif
  }
  EXPECT_TRUE(sawRetired);
  EXPECT_TRUE(sawLive);
}

// The downloadable blocklist is evaluated against the host's adapter and
// written into the profile as gfx.blacklist.* prefs. While declared it is not
// evaluated: the profile is left as it was.
TEST(StealthGfxFeatureStatus, TheDownloadedBlocklistLeavesTheProfileAlone)
{
  Declared declared(kUhd620);
  Preferences::SetInt("gfx.blacklist.webgl2", nsIGfxInfo::FEATURE_DISCOURAGED);
  auto restore =
      MakeScopeExit([] { Preferences::ClearUser("gfx.blacklist.webgl2"); });
  nsCOMPtr<nsIGfxInfo> gfxInfo = components::GfxInfo::Service();
  nsCOMPtr<nsIObserver> observer = do_QueryInterface(gfxInfo);
  ASSERT_TRUE(observer);
  // Before the hook the list was evaluated: this entry either matched (the
  // pref became BLOCKED_DEVICE) or did not (the pref was removed).
  observer->Observe(nullptr, "blocklist-data-gfxItems",
                    u"os:All\tfeature:WEBGL2\tfeatureStatus:BLOCKED_DEVICE"
                    u"\tblockID:stealth");
  EXPECT_EQ(Preferences::GetInt("gfx.blacklist.webgl2", -1),
            int32_t(nsIGfxInfo::FEATURE_DISCOURAGED));
}

TEST(StealthGfxFeatureStatus, NoSuggestedDriverVersionWhileDeclared)
{
  Declared declared(kRtx3060);
  Preferences::SetCString("gfx.blacklist.suggested-driver-version", "1.2.3"_ns);
  auto restore = MakeScopeExit([] {
    Preferences::ClearUser("gfx.blacklist.suggested-driver-version");
  });
  nsCOMPtr<nsIGfxInfo> gfxInfo = components::GfxInfo::Service();
  nsAutoString version;
  ASSERT_EQ(gfxInfo->GetFeatureSuggestedDriverVersion(
                nsIGfxInfo::FEATURE_WEBGL2, version),
            NS_OK);
  EXPECT_TRUE(version.IsEmpty());
}

#ifdef MOZ_WIDGET_GTK
// The host's GL stack (glxtest: the host's libEGL, libGL, libpci, libdrm, a
// 4 s timeout) is never read. Before this, GetTestType came from that child
// and WEBGL_OPENGL was blocked when it was empty, so one slow or failed
// glxtest took WebGL away for the whole session. A fresh GfxInfo is used
// because the process-wide service was filled in at startup, before any
// declaration existed (this binary starts as stock Firefox).
TEST(StealthGfxFeatureStatus, TheHostIsNotProbedWhileDeclared)
{
  Declared declared(kRtx3060);

  // No child, whatever was fired before: it reports "not fired".
  EXPECT_FALSE(widget::GfxInfo::FireGLXTestProcess());

  RefPtr<widget::GfxInfo> info = new widget::GfxInfo();
  ASSERT_EQ(info->Init(), NS_OK);
  nsCOMPtr<nsIGfxInfo> gfxInfo = info.get();

  nsAutoString testType;
  ASSERT_EQ(gfxInfo->GetTestType(testType), NS_OK);
  EXPECT_TRUE(testType.EqualsLiteral("EGL"));

  nsAutoCString failure;
  int32_t status = nsIGfxInfo::FEATURE_STATUS_INVALID;
  ASSERT_EQ(gfxInfo->GetFeatureStatus(nsIGfxInfo::FEATURE_WEBGL_OPENGL,
                                      failure, &status),
            NS_OK);
  EXPECT_EQ(status, int32_t(nsIGfxInfo::FEATURE_STATUS_OK));
  EXPECT_TRUE(failure.IsEmpty());

  // No adapter, driver or DRM device of the host is reported.
  nsAutoString text;
  ASSERT_EQ(gfxInfo->GetAdapterDescription(text), NS_OK);
  EXPECT_TRUE(text.IsEmpty());
  ASSERT_EQ(gfxInfo->GetAdapterDriverVendor(text), NS_OK);
  EXPECT_TRUE(text.IsEmpty());
  nsAutoCString drm;
  ASSERT_EQ(gfxInfo->GetDrmRenderDevice(drm), NS_OK);
  EXPECT_TRUE(drm.IsEmpty());
}

// Not declared (the engine off, stock Firefox): the two hooks give the way
// back to Mozilla's code, so glxtest probes and GetData reads it, as stock
// Firefox does; a run that left WebGL with neither the probe nor a
// declaration had no WebGL at all. The functions are asked directly: a real
// GfxInfo here would spawn the host's glxtest.
TEST(StealthGfxFeatureStatus, TheHostIsProbedAsStockWhenNothingIsDeclared)
{
  // A gtest runs before XRE_mainRun reads the profile's preferences: say they
  // were read, as in a real launch, and put it back at the end.
  StealthSetUserPrefsReadForTesting(true);
  auto restore =
      MakeScopeExit([] { StealthSetUserPrefsReadForTesting(false); });
  Preferences::ClearUser(kSeedPref);
  ASSERT_FALSE(StealthEngineActive());
  EXPECT_FALSE(StealthNoHostGLProbe());

  nsAutoCString testType("untouched");
  bool glxTestError = true;
  uint32_t adapterRAM = 42;
  bool isWayland = true;
  bool isXWayland = true;
  EXPECT_FALSE(StealthFillGtkGfxInfoWithoutHost(testType, glxTestError,
                                                adapterRAM, isWayland,
                                                isXWayland));
  EXPECT_TRUE(testType.EqualsLiteral("untouched"));
  EXPECT_TRUE(glxTestError);
  EXPECT_EQ(adapterRAM, 42u);

  // The control: declared, both hooks answer.
  Declared declared(kRtx3060);
  EXPECT_TRUE(StealthNoHostGLProbe());
  EXPECT_TRUE(StealthFillGtkGfxInfoWithoutHost(testType, glxTestError,
                                               adapterRAM, isWayland,
                                               isXWayland));
  EXPECT_TRUE(testType.EqualsLiteral("EGL"));
}

// Before the profile's preferences are read the declaration is unknown (the
// defaults say the engine is off even for a declared launch): nothing probes
// the host and GfxInfo is filled without it, whatever the defaults say.
TEST(StealthGfxFeatureStatus, NothingProbesTheHostBeforeTheProfilePrefsAreRead)
{
  StealthSetUserPrefsReadForTesting(false);
  Preferences::ClearUser(kSeedPref);
  ASSERT_FALSE(StealthEngineActive());
  EXPECT_TRUE(StealthNoHostGLProbe());

  nsAutoCString testType;
  bool glxTestError = true;
  uint32_t adapterRAM = 42;
  bool isWayland = false;
  bool isXWayland = false;
  EXPECT_TRUE(StealthFillGtkGfxInfoWithoutHost(testType, glxTestError,
                                               adapterRAM, isWayland,
                                               isXWayland));
  EXPECT_TRUE(testType.EqualsLiteral("EGL"));
  EXPECT_FALSE(glxTestError);
  EXPECT_EQ(adapterRAM, 0u);
}

// The launcher a test hands to the hook: counts the launches, spawns nothing.
static int sFakeProbeLaunches = 0;
static bool FakeHostGLProbeLauncher() {
  ++sFakeProbeLaunches;
  return true;
}

// The hook right after the profile's preferences are read (nsAppRunner): with
// the engine off, stock Firefox, Mozilla's early host GL probe is launched
// there, before any GfxInfo::GetData (whose 4 s timeout failed under load and
// left WebGL off). It never ran at all, since the early fire in
// XRE_mainStartup is before the preferences are read and refuses.
TEST(StealthGfxFeatureStatus, TheHostProbeIsLaunchedAsSoonAsThePrefsAreReadWithTheEngineOff)
{
  StealthSetUserPrefsReadForTesting(true);
  auto restore =
      MakeScopeExit([] { StealthSetUserPrefsReadForTesting(false); });
  Preferences::ClearUser(kSeedPref);
  ASSERT_FALSE(StealthEngineActive());

  sFakeProbeLaunches = 0;
  widget::StealthFireHostGLProbeIfStock(FakeHostGLProbeLauncher);
  EXPECT_EQ(sFakeProbeLaunches, 1);
}

// Nothing is launched with the engine on (the host is never read), nor before
// the preferences are read (the declaration is not known yet).
TEST(StealthGfxFeatureStatus, TheHostProbeIsNotLaunchedWithTheEngineOnOrBeforeThePrefsAreRead)
{
  auto restore =
      MakeScopeExit([] { StealthSetUserPrefsReadForTesting(false); });
  sFakeProbeLaunches = 0;

  StealthSetUserPrefsReadForTesting(true);
  {
    Declared declared(kRtx3060);
    ASSERT_TRUE(StealthEngineActive());
    widget::StealthFireHostGLProbeIfStock(FakeHostGLProbeLauncher);
    EXPECT_EQ(sFakeProbeLaunches, 0);
  }

  StealthSetUserPrefsReadForTesting(false);
  Preferences::ClearUser(kSeedPref);
  ASSERT_FALSE(StealthEngineActive());
  widget::StealthFireHostGLProbeIfStock(FakeHostGLProbeLauncher);
  EXPECT_EQ(sFakeProbeLaunches, 0);
}
#endif
