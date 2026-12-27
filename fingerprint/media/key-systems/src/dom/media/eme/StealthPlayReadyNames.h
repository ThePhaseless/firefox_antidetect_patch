/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// A retail Firefox on Windows knows the three PlayReady key systems and refuses
// their configuration when the site may not use the CDM ("Key system
// configuration is not supported"); a build without the Media Foundation CDM
// refused the name ("Key system is unsupported"). Mozilla's own code gives the
// Windows answer once the name is known: no request is built for it, and the
// configuration is refused.

#ifndef DOM_MEDIA_EME_STEALTHPLAYREADYNAMES_H_
#define DOM_MEDIA_EME_STEALTHPLAYREADYNAMES_H_

#include "mozilla/dom/KeySystemNames.h"
#include "nsString.h"

namespace mozilla {

// STEALTH-MIRROR(playready-key-systems): the names that
// IsPlayReadyKeySystemAndSupported accepts on Windows.
inline constexpr char kStealthPlayReadyName[] =
    "com.microsoft.playready.recommendation";
inline constexpr char kStealthPlayReadyHardwareName[] =
    "com.microsoft.playready.recommendation.3000";
inline constexpr char kStealthPlayReadyClearLeadName[] =
    "com.microsoft.playready.recommendation.3000.clearlead";
#ifdef MOZ_WMF_CDM
// <string_view> is not a wrapped header, so ours do not include it.
constexpr bool StealthSameName(const char* aOurs, const char* aMozillas) {
  return *aOurs == *aMozillas &&
         (!*aOurs || StealthSameName(aOurs + 1, aMozillas + 1));
}
static_assert(StealthSameName(kStealthPlayReadyName, kPlayReadyKeySystemName));
static_assert(StealthSameName(kStealthPlayReadyHardwareName,
                              kPlayReadyKeySystemHardware));
static_assert(StealthSameName(kStealthPlayReadyClearLeadName,
                              kPlayReadyHardwareClearLeadKeySystemName));
#endif

// With the CDM in the build Mozilla's code answers alone.
inline bool StealthIsPlayReadyNameWithoutCdm(const nsAString& aKeySystem) {
#ifdef MOZ_WMF_CDM
  return false;
#else
  return aKeySystem.EqualsLiteral(kStealthPlayReadyName) ||
         aKeySystem.EqualsLiteral(kStealthPlayReadyHardwareName) ||
         aKeySystem.EqualsLiteral(kStealthPlayReadyClearLeadName);
#endif
}

inline bool StealthKnowsKeySystem(const nsAString& aKeySystem,
                                  bool aMozillaKnows) {
  return aMozillaKnows || StealthIsPlayReadyNameWithoutCdm(aKeySystem);
}

}  // namespace mozilla

#endif  // DOM_MEDIA_EME_STEALTHPLAYREADYNAMES_H_
