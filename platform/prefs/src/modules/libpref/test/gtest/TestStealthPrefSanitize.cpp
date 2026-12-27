/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"

#include "StealthPrefSanitize.h"
#include "mozilla/Preferences.h"
#include "nsPrintfCString.h"
#include "nsString.h"

// The names Preferences.cpp let through to content processes through its
// override list entry "zoom.stealth.": every name that starts with it.
TEST(StealthPrefSanitize, ThePrefixIsAllowedInContent)
{
  EXPECT_TRUE(StealthPrefAllowedInContent("zoom.stealth.screen.width"));
  EXPECT_TRUE(StealthPrefAllowedInContent("zoom.stealth.x"));
  EXPECT_TRUE(StealthPrefAllowedInContent("zoom.stealth."));
}

// Negative control: names outside the prefix are not ours to allow, so
// Mozilla's own rules keep deciding them.
TEST(StealthPrefSanitize, NamesOutsideThePrefixAreNotAllowed)
{
  EXPECT_FALSE(StealthPrefAllowedInContent("zoom.stealth"));
  EXPECT_FALSE(StealthPrefAllowedInContent("zoom.stealthy"));
  EXPECT_FALSE(StealthPrefAllowedInContent("zoom.other"));
  EXPECT_FALSE(StealthPrefAllowedInContent("zoom."));
  EXPECT_FALSE(StealthPrefAllowedInContent("ui.x"));
  EXPECT_FALSE(StealthPrefAllowedInContent("datareporting.policy.x"));
  EXPECT_FALSE(StealthPrefAllowedInContent(""));
}

// What a content process is sent goes through Preferences.cpp, where the line of
// ours asks this function. Each serialized pref starts with its type, the locked
// flag, then the sanitized flag ('S' or '-') and its name, length first. A
// user-set string pref with no default value is sanitized by Mozilla's rule, so
// without the line a pref of ours would be sent sanitized like the control.
TEST(StealthPrefSanitize, PreferencesSendsOurStringPrefToContentUnsanitized)
{
  static const char kOurs[] = "zoom.stealth.gtest.value";
  static const char kControl[] = "gtest.stealth.control";
  mozilla::Preferences::SetCString(kOurs, "kept"_ns);
  mozilla::Preferences::SetCString(kControl, "dropped"_ns);

  nsCString sent;
  mozilla::Preferences::SerializePreferences(
      sent, /* aIsDestinationWebContentProcess */ true);

  EXPECT_NE(sent.Find(nsPrintfCString("S--:%zu/%s", strlen(kOurs), kOurs)),
            kNotFound);
  EXPECT_NE(
      sent.Find(nsPrintfCString("S-S:%zu/%s", strlen(kControl), kControl)),
      kNotFound);

  mozilla::Preferences::ClearUser(kOurs);
  mozilla::Preferences::ClearUser(kControl);
}
