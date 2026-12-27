/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// A whole declared machine for a gtest that turns the engine on and reaches the
// declaration gate. What is declared comes from the gate's own tables
// (StealthGateDeclarationsForTests): a pref the gate starts to require is declared here
// without a second list to keep.

#ifndef GFX_STEALTHTESTWHOLEDECLARATION_H
#define GFX_STEALTHTESTWHOLEDECLARATION_H

#include <string>

#include "StealthDeclarationGate.h"
#include "mozilla/Assertions.h"
#include "mozilla/Preferences.h"
#include "nsCOMPtr.h"
#include "nsDirectoryServiceDefs.h"
#include "nsDirectoryServiceUtils.h"
#include "nsIFile.h"
#include "nsNetUtil.h"
#include "nsReadableUtils.h"
#include "nsString.h"
#include "prio.h"

namespace mozilla::gfx {

// A zip with one empty file at its root: what the gate's branding declaration
// asks of the archive (StealthBrandingDeclaredArchive): a regular file, a zip,
// and only names without a slash.
inline nsCString StealthTestWriteBrandingZip(nsCOMPtr<nsIFile>& aFile) {
  std::string zip;
  const auto u16 = [&zip](uint16_t aValue) {
    zip += char(aValue & 0xFF);
    zip += char(aValue >> 8);
  };
  const auto u32 = [&u16](uint32_t aValue) {
    u16(uint16_t(aValue & 0xFFFF));
    u16(uint16_t(aValue >> 16));
  };
  // The local header of "a": version 10, no flags, stored, no time, no date,
  // no crc, empty (31 bytes with the name).
  u32(0x04034B50);
  u16(10), u16(0), u16(0), u16(0), u16(0);
  u32(0), u32(0), u32(0);
  u16(1), u16(0);
  zip += 'a';
  const uint32_t centralOffset = uint32_t(zip.size());
  // The central directory entry of "a" (47 bytes with the name).
  u32(0x02014B50);
  u16(10), u16(10), u16(0), u16(0), u16(0), u16(0);
  u32(0), u32(0), u32(0);
  u16(1), u16(0), u16(0), u16(0), u16(0);
  u32(0), u32(0);
  zip += 'a';
  const uint32_t centralSize = uint32_t(zip.size()) - centralOffset;
  // The end of the central directory: one entry.
  u32(0x06054B50);
  u16(0), u16(0), u16(1), u16(1);
  u32(centralSize), u32(centralOffset);
  u16(0);
  nsresult rv = NS_GetSpecialDirectory(NS_OS_TEMP_DIR, getter_AddRefs(aFile));
  MOZ_RELEASE_ASSERT(NS_SUCCEEDED(rv));
  rv = aFile->AppendNative("stealth-gtest-whole-declaration-brand.zip"_ns);
  MOZ_RELEASE_ASSERT(NS_SUCCEEDED(rv));
  PRFileDesc* fd = nullptr;
  rv = aFile->OpenNSPRFileDesc(PR_WRONLY | PR_CREATE_FILE | PR_TRUNCATE, 0600,
                               &fd);
  MOZ_RELEASE_ASSERT(NS_SUCCEEDED(rv) && fd);
  const int32_t written = PR_Write(fd, zip.data(), int32_t(zip.size()));
  PR_Close(fd);
  MOZ_RELEASE_ASSERT(written == int32_t(zip.size()));
  nsAutoCString spec;
  rv = NS_GetURLSpecFromFile(aFile, spec);
  MOZ_RELEASE_ASSERT(NS_SUCCEEDED(rv));
  return nsCString(spec);
}

// The engine on with every declaration the gate reads, for the life of the
// object; nothing declared after it, whatever the test did.
class StealthTestWholeDeclaration {
 public:
  // The screen in CSS pixels and in device pixels, the work area in device
  // pixels, the scale the declaration was made at, and the frame of the cell
  // of capture r14 (12, 128, 124, 52).
  StealthTestWholeDeclaration(float aScale, int32_t aCssWidth,
                              int32_t aCssHeight, int32_t aDeviceWidth,
                              int32_t aDeviceHeight, int32_t aAvailWidth,
                              int32_t aAvailHeight) {
    const nsCString archive = StealthTestWriteBrandingZip(mArchive);
    // First everything the gate lists, each with a value it accepts: a text
    // that is not empty, a number at its floor (0 where 0 is declared: a text
    // quality of 1 is refused where it is read), and 1 for the rasteriser.
    for (const auto& d : StealthGateDeclarationsForTests()) {
      if (d.mIsText) {
        Preferences::SetCString(d.mName, "x"_ns);
      } else if (StringBeginsWith(nsDependentCString(d.mName),
                                  "gfx.font_rendering."_ns)) {
        Preferences::SetInt(d.mName, 1);
      } else {
        Preferences::SetInt(d.mName, d.mFloor);
      }
    }
    // Then the values a reader checks too, and the machine of the test.
    Preferences::SetCString("zoom.stealth.webgl.persona",
                            "renderer=ANGLE (Intel, Intel(R) UHD Graphics "
                            "Direct3D11 vs_5_0 ps_5_0, D3D11-27.20.100.9168)\n"
                            "vendor=Google Inc. (Intel)\n"
                            "int_params=3379|16384"_ns);
    Preferences::SetCString("zoom.stealth.branding.archive", archive);
    const struct {
      const char* mName;
      int32_t mValue;
    } ints[] = {
        {"zoom.stealth.screen.taskbar_px", 40},
        {"zoom.stealth.screen.color_depth", 24},
        {"zoom.stealth.screen.frame_border", 12},
        {"zoom.stealth.screen.maximized_ui", 128},
        {"zoom.stealth.screen.popup_ui", 124},
        {"zoom.stealth.screen.normal_ui", 149},
        {"zoom.stealth.screen.compact_ui", 128},
        {"zoom.stealth.screen.popup_client_top", 52},
        {"zoom.stealth.screen.min_track_width", 232},
        {"zoom.stealth.screen.min_track_height", 64},
        {"zoom.stealth.screen.avail_device_width", aAvailWidth},
        {"zoom.stealth.screen.avail_device_height", aAvailHeight},
        {"zoom.stealth.screen.device_width", aDeviceWidth},
        {"zoom.stealth.screen.device_height", aDeviceHeight},
        {"zoom.stealth.screen.width", aCssWidth},
        {"zoom.stealth.screen.height", aCssHeight},
        {"ui.primaryPointerCapabilities", 1},
        {"ui.allPointerCapabilities", 1},
        {"zoom.stealth.hw_concurrency", 8},
        {"media.cubeb.force_sample_rate", 48000},
        {"zoom.stealth.audio.max_channel_count", 2},
        {"zoom.stealth.audio.output_latency_ms", 10},
    };
    for (const auto& i : ints) {
      Preferences::SetInt(i.mName, i.mValue);
    }
    Preferences::SetFloat("layout.css.devPixelsPerPx", aScale);
    // Last: the seed turns the engine on.
    Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
  }

  ~StealthTestWholeDeclaration() {
    Preferences::ClearUser("zoom.stealth.fpp.hw_seed");
    for (const auto& d : StealthGateDeclarationsForTests()) {
      Preferences::ClearUser(d.mName);
    }
    Preferences::ClearUser("zoom.stealth.webgl.persona");
    Preferences::ClearUser("layout.css.devPixelsPerPx");
    if (mArchive) {
      mArchive->Remove(false);
    }
  }

 private:
  nsCOMPtr<nsIFile> mArchive;
};

}  // namespace mozilla::gfx

#endif  // GFX_STEALTHTESTWHOLEDECLARATION_H
