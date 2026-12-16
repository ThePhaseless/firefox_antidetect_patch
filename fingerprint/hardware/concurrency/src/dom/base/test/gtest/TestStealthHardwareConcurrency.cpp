/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The core count a page and a worker read from navigator.hardwareConcurrency is
// the declared one, never the host's (fingerprint/hardware/concurrency). It is
// born in RuntimeService::ClampedHardwareConcurrency, which Navigator and
// WorkerNavigator both ask; the hook there answers the pref before the host's
// count is read and before the resistFingerprinting branches.

#include <algorithm>

#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/StaticPrefs_dom.h"
#include "mozilla/dom/workerinternals/RuntimeService.h"
#include "prsystem.h"

// In the namespace itself, not by using-directives: this file shares a unified
// translation unit with others that have their own.
namespace mozilla::dom {

namespace {

// Sets the declared core count, clears it at the end of the test.
struct DeclaredHardwareConcurrency {
  explicit DeclaredHardwareConcurrency(int32_t aCores) {
    Preferences::SetInt("zoom.stealth.hw_concurrency", aCores);
  }
  ~DeclaredHardwareConcurrency() {
    Preferences::ClearUser("zoom.stealth.hw_concurrency");
  }
};

}  // namespace

// The count is offset from the host's by 8, above the 4 and 8 of the
// resistFingerprinting branches and above any dom.maxHardwareConcurrency clamp,
// so no path of Firefox can pass for the declared one.
TEST(StealthHardwareConcurrency, RuntimeServiceAnswersTheDeclaredCountAtBirth)
{
  workerinternals::RuntimeService* rts =
      workerinternals::RuntimeService::GetOrCreateService();
  ASSERT_TRUE(rts);

  const int32_t host = PR_GetNumberOfProcessors();
  ASSERT_GT(host, 0);

  {
    const uint32_t want = uint32_t(host + 8);
    DeclaredHardwareConcurrency declared(host + 8);
    EXPECT_EQ(rts->ClampedHardwareConcurrency(false, false), want);
    EXPECT_EQ(rts->ClampedHardwareConcurrency(true, false), want);
    EXPECT_EQ(rts->ClampedHardwareConcurrency(false, true), want);
  }

#ifndef XP_MACOSX  // macOS counts physical cores
  // Nothing declared (stock Firefox): the host's count, clamped by the pref.
  {
    DeclaredHardwareConcurrency undeclared(-1);
    EXPECT_EQ(rts->ClampedHardwareConcurrency(false, false),
              std::min(uint32_t(host),
                       uint32_t(StaticPrefs::dom_maxHardwareConcurrency())));
  }
#endif
}

}  // namespace mozilla::dom
