/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The declared values of the audio output (dom/media/StealthAudioContextValues.h).
// The channel count is born where Firefox asks the host for it, so the declared
// number is the one the output device has for every reader.

#include "CubebUtils.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"

using namespace mozilla;

TEST(StealthAudioOutput, TheOutputDeviceHasTheDeclaredChannels)
{
  const char* pref = "zoom.stealth.audio.max_channel_count";
  // A number no runner's device has, so the host cannot answer it by chance.
  Preferences::SetInt(pref, 7);
  EXPECT_EQ(CubebUtils::MaxNumberOfChannels(), 7u);
  Preferences::ClearUser(pref);
}
