/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthFcEmptyConfig.h"

#include <fontconfig/fontconfig.h>

#include "mozilla/Assertions.h"

static FcConfig* CreateEmptyConfig() {
  // FcConfigCreate parses nothing: no fonts.conf, no FONTCONFIG_FILE, no
  // directory. Everything the host would put in is simply never asked for.
  //
  // No way back to the host: if fontconfig cannot give us an empty
  // configuration, the next FcInit() would load the system one and the
  // browser would run on the host's fonts. The process stops instead.
  FcConfig* config = FcConfigCreate();
  MOZ_RELEASE_ASSERT(config, "fontconfig: no empty configuration");
  // A configuration starts with a 30 s rescan interval. With 0,
  // FcInitBringUptoDate returns before FcInitReinitialize (which would load
  // the system configuration), and gfxFcPlatformFontList starts no timer.
  MOZ_RELEASE_ASSERT(FcConfigSetRescanInterval(config, 0),
                     "fontconfig: rescan interval not set");
  MOZ_RELEASE_ASSERT(FcConfigSetCurrent(config),
                     "fontconfig: empty configuration not installed");
  // The reference FcConfigCreate gave stays ours: the configuration lives as
  // long as the process, whatever FcConfigSetCurrent does with its count.
  return config;
}

FcConfig* StealthFcEmptyConfig() {
  // Initialised once (thread-safe static): later calls must not replace the
  // configuration, or the fonts already added to it would go.
  static FcConfig* const sConfig = CreateEmptyConfig();
  return sConfig;
}

char16_t StealthPasswordCharacterCore(bool aBundleOnly,
                                      char16_t aOtherCharacter) {
  return aBundleOnly ? kStealthWindowsPasswordCharacter : aOtherCharacter;
}

bool StealthAnswersPasswordCharacter() { return true; }

char16_t StealthPasswordCharacter(char16_t aHeldCharacter) {
  return StealthPasswordCharacterCore(StealthAnswersPasswordCharacter(),
                                      aHeldCharacter);
}
