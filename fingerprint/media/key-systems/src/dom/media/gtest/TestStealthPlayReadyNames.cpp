/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The three PlayReady key systems (dom/media/eme/StealthPlayReadyNames.h): a
// build without the CDM knows them as a retail Firefox on Windows does, so the
// refusal a page reads is the one of the configuration, not of the name.

#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/dom/MediaKeySystemAccess.h"
#include "mozilla/dom/MediaKeySystemAccessManager.h"
#include "nsString.h"

using mozilla::Preferences;
using mozilla::dom::MediaKeySystemAccess;
using mozilla::dom::MediaKeySystemAccessRequest;
using mozilla::dom::MediaKeySystemConfiguration;
using mozilla::dom::MediaKeySystemStatus;

static MediaKeySystemStatus StatusOf(const char16_t* aKeySystem) {
  mozilla::dom::Sequence<MediaKeySystemConfiguration> configs;
  MediaKeySystemAccessRequest request(nsDependentString(aKeySystem), configs);
  nsAutoCString message;
  return MediaKeySystemAccess::GetKeySystemStatus(request, message);
}

TEST(StealthPlayReadyNames, TheStatusKnowsTheWindowsNames)
{
  Preferences::SetBool("media.eme.enabled", true);
#ifndef MOZ_WMF_CDM
  for (const char16_t* name :
       {u"com.microsoft.playready.recommendation",
        u"com.microsoft.playready.recommendation.3000",
        u"com.microsoft.playready.recommendation.3000.clearlead"}) {
    EXPECT_EQ(StatusOf(name), MediaKeySystemStatus::Available)
        << NS_ConvertUTF16toUTF8(name).get();
  }
#endif
  for (const char16_t* name :
       {u"com.microsoft.playready", u"com.microsoft.playready.hardware",
        u"com.microsoft.playready.software"}) {
    EXPECT_EQ(StatusOf(name), MediaKeySystemStatus::Cdm_not_supported)
        << NS_ConvertUTF16toUTF8(name).get();
  }
  Preferences::ClearUser("media.eme.enabled");
}
