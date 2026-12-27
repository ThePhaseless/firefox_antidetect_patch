/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthDeclarationGate.h"
#include "StealthGfxFeatureStatus.h"
#include "mozilla/widget/StealthDeclaredScreen.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "mozilla/AppUnits.h"
#include "mozilla/Assertions.h"
#include "mozilla/Atomics.h"
#include "mozilla/gfx/StealthRefuse.h"
#include "mozilla/Preferences.h"
#include "nsXULAppAPI.h"
#include "mozilla/StaticPrefs_dom.h"
#include "mozilla/StaticPrefs_layout.h"
#include "mozilla/StaticPrefs_media.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "mozilla/net/StealthBranding.h"
#include "nsIFile.h"
#include "nsString.h"

#ifdef XP_WIN
#  include "../../toolkit/xre/StealthWindowsVersion.h"
#endif

namespace mozilla {
namespace gfx {

namespace {

// The refusal of a missing declaration, one sentence for every list below.
[[noreturn]] void RefuseUndeclared(const char* aName) {
  StealthRefuse(
      "stealth: %s is not declared. Engine rule 7 - a finite-domain value "
      "lives only in invisible_core, and a missing declaration refuses "
      "rather than falling back to a compiled default or to the host. "
      "Launch through invisible_core, or clear zoom.stealth.fpp.hw_seed to "
      "run as stock Firefox.",
      aName);
}

// One row per declaration whose domain is finite, i.e. per value that
// the core is the single source of. Adding a declared surface means
// adding a row here, and forgetting to is caught the first time a profile is
// generated without it rather than by a page noticing months later.
//
// The message names the pref, not "a declaration", because the person reading
// it is looking at a browser that refused to start and needs to know which one.
// The string prefs are DataMutexString, so reading one means taking the lock
// and copying out; there is no accessor that hands back a plain string.
struct StringDeclaration {
  const char* mName;
  bool (*mIsEmpty)();
};

struct IntDeclaration {
  const char* mName;
  int32_t (*mGet)();
  int32_t mFloor;  // a value below this means "not declared"
};

const StringDeclaration kStrings[] = {
    {"zoom.stealth.fonts.manifest", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_fonts_manifest();
       return lock->IsEmpty();
     }},
    {"zoom.stealth.media.decode_support", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_media_decode_support();
       return lock->IsEmpty();
     }},
    {"zoom.stealth.media.decoding_info", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_media_decoding_info();
       return lock->IsEmpty();
     }},
    // The WebRTC encode set, added 2026-11-01. Missing, encodingInfo's
    // H.264 row would follow the OpenH264 plugin and the host's platform
    // encoders, and the H.264 gate the GPU blocklist.
    {"zoom.stealth.media.encode_support", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_media_encode_support();
       return lock->IsEmpty();
     }},
    // The WebGPU adapter, added 2026-10-31. Missing, a page would read the
    // host's adapter: its backend, its features, its limits, and on a
    // machine with no GPU an isFallbackAdapter of true.
    {"zoom.stealth.webgpu.adapter", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_webgpu_adapter();
       return lock->IsEmpty();
     }},
    // The graphics feature decisions, added 2026-11-01. Missing, Mozilla
    // would decide WebGL2, ANGLE, WebGPU and the video paths from this
    // machine's adapter. Validated in full by StealthGfxFeatureStatus.cpp.
    {"zoom.stealth.gfx.feature_status", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_gfx_feature_status();
       return lock->IsEmpty();
     }},
    // The WebGL renderer and vendor, added 2026-11-01, now two lines of the
    // one pref that carries the GPU a page reads (StealthReadWebGLPersona).
    // Empty, ClientWebGLContext reports the host's own GL strings.
    {"zoom.stealth.webgl.persona", []() -> bool {
       const StealthWebGLPersona persona = StealthReadWebGLPersona();
       return persona.mRenderer.IsEmpty() || persona.mVendor.IsEmpty();
     }},
    {"zoom.stealth.webgpu.features", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_webgpu_features();
       return lock->IsEmpty();
     }},
    {"zoom.stealth.webgpu.limits", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_webgpu_limits();
       return lock->IsEmpty();
     }},
    {"zoom.stealth.text.coverage_ladder", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_text_coverage_ladder();
       return lock->IsEmpty();
     }},
    // The speech-synthesis voice list, added 2026-08-09 with the six ints
    // below. When it is empty SpeechSynthesis::GetVoices falls through to
    // nsSynthVoiceRegistry, i.e. the OS TTS registry - which names the real
    // operating system and every language pack installed on it, in one
    // `speechSynthesis.getVoices()`.
    {"zoom.stealth.voices.list", []() -> bool {
       auto lock = StaticPrefs::zoom_stealth_voices_list();
       return lock->IsEmpty();
     }},
    // The branding a page reads, added 2026-10-16. Missing, it would serve
    // the build's own brand: the compiled fallback this gate exists against.
    // "Not declared" here also means "not usable": the same predicate the
    // content sandbox uses to open the archive, so a launch this gate lets
    // through is one whose content processes can read the files.
    {"zoom.stealth.branding.archive", []() -> bool {
       nsCOMPtr<nsIFile> archive =
           mozilla::net::StealthBrandingDeclaredArchive();
       return !archive;
     }},
};

const IntDeclaration kInts[] = {
    {"zoom.stealth.screen.taskbar_px",
     []() { return StaticPrefs::zoom_stealth_screen_taskbar_px(); }, 0},
    {"zoom.stealth.screen.color_depth",
     []() { return StaticPrefs::zoom_stealth_screen_color_depth(); }, 1},
    // Firefox's own pref, which the core declares: BrowserParent hands its
    // value to every content process (-1, Mozilla's default, asks the host).
    {"dom.maxtouchpoints.testing.value",
     []() { return StaticPrefs::dom_maxtouchpoints_testing_value(); }, 0},
    // The FreeType hinting style and antialias, added 2026-08-16. Without
    // them `PrepareFontOptions` goes back to asking the fontconfig pattern,
    // that is, the machine: same binary, same page, different pixel hash as
    // `/etc/fonts` varies - 3842037683 with the host (which here is
    // `hintslight`), 1512591551 with an empty configuration, 2489286717 with
    // `hintnone`, measured through the product.
    //
    // The floor is 0 and the sentinel is -1, because 0 is a legal value for
    // both: `FC_HINT_NONE` is 0 and so is antialias off.
    //
    // They are read only by the GTK branch, and the gate requires them on
    // every platform on purpose: a declaration that holds for one build only
    // is a declaration somebody will forget to ship, and the build that
    // forgets it is not the one that notices.
    // The Windows text quality, added 2026-10-19 ([B362]): read by
    // gfxDWriteFonts' GetSystemTextQuality instead of SystemParametersInfo.
    // Required on both platforms, like the cleartype_params it gates: a
    // profile is complete or it is not. The floor refuses the undeclared -1;
    // a value outside 0/4/5 is refused where it is read.
    {"zoom.stealth.text.system_quality",
     []() { return StaticPrefs::zoom_stealth_text_system_quality(); }, 0},
    {"zoom.stealth.text.freetype_hintstyle",
     []() { return StaticPrefs::zoom_stealth_text_freetype_hintstyle(); }, 0},
    {"zoom.stealth.text.freetype_antialias",
     []() { return StaticPrefs::zoom_stealth_text_freetype_antialias(); }, 0},
    // The window geometry, in DEVICE pixels since firefox-38 (B258, B261).
    // Until then four CSS integers - window_x, window_y, chrome_w, chrome_h -
    // added 2026-08-09 after screenX + outerWidth came to 1924 on a 1920
    // screen. The group is still declared whole or not at all, for the same
    // reason. Floors: a maximized window and a popup always have UI above
    // their content, a work area narrower than 320 is a bug; the border and
    // the popup position may be 0, so the sentinel is -1.
    {"zoom.stealth.screen.frame_border",
     []() { return StaticPrefs::zoom_stealth_screen_frame_border(); }, 0},
    {"zoom.stealth.screen.maximized_ui",
     []() { return StaticPrefs::zoom_stealth_screen_maximized_ui(); }, 1},
    {"zoom.stealth.screen.popup_ui",
     []() { return StaticPrefs::zoom_stealth_screen_popup_ui(); }, 1},
    // The bar of a restored main window at the two UI densities.
    {"zoom.stealth.screen.normal_ui",
     []() { return StaticPrefs::zoom_stealth_screen_normal_ui(); }, 1},
    {"zoom.stealth.screen.compact_ui",
     []() { return StaticPrefs::zoom_stealth_screen_compact_ui(); }, 1},
    // The popup's client top, added with the out-of-process frame's
    // pre-matrix origin: a popup's client area always starts below its top.
    {"zoom.stealth.screen.popup_client_top",
     []() { return StaticPrefs::zoom_stealth_screen_popup_client_top(); }, 1},
    // Windows' minimum window size at the declared scale.
    {"zoom.stealth.screen.min_track_width",
     []() { return StaticPrefs::zoom_stealth_screen_min_track_width(); }, 1},
    {"zoom.stealth.screen.min_track_height",
     []() { return StaticPrefs::zoom_stealth_screen_min_track_height(); }, 1},
    {"zoom.stealth.screen.avail_device_width",
     []() { return StaticPrefs::zoom_stealth_screen_avail_device_width(); },
     320},
    {"zoom.stealth.screen.avail_device_height",
     []() { return StaticPrefs::zoom_stealth_screen_avail_device_height(); },
     240},
    // The declared screen in device pixels.
    {"zoom.stealth.screen.device_width",
     []() { return StaticPrefs::zoom_stealth_screen_device_width(); }, 320},
    {"zoom.stealth.screen.device_height",
     []() { return StaticPrefs::zoom_stealth_screen_device_height(); }, 240},
    // The CSS interaction media features, added 2026-08-09. Floor 1 rather
    // than 0: PointerCapabilities::None is a legal value of the enum and a
    // nonsensical value for a machine somebody is browsing from, so a zero
    // here is a bug rather than a persona.
    {"ui.primaryPointerCapabilities",
     []() { return Preferences::GetInt("ui.primaryPointerCapabilities", -1); }, 1},
    {"ui.allPointerCapabilities",
     []() { return Preferences::GetInt("ui.allPointerCapabilities", -1); }, 1},
    // Six that this gate did NOT cover until 2026-08-09, and every one of
    // them is declared unconditionally by the core. That is exactly
    // what made the hole invisible: nothing is broken in normal operation,
    // so no measurement could see it. What it costs is the refusal - if any
    // of these six ever went missing (a refactor dropping a line from
    // prefs.py, an older launcher, a direct launch), the engine would not
    // stop. It would read the REAL MACHINE and carry on:
    //
    //   screen.width / height  -> the Screen objects (StealthDeclaredScreens)
    //                             stay the real monitor's, and nsScreen,
    //                             the media features and GetOuterSize
    //                             read it
    //   hw_concurrency         -> the real CPU core count, on the main
    //                             thread AND inside every Worker
    //   force_sample_rate      -> the real device rate through cubeb
    //   audio.max_channel_count-> the real sound card's channel count
    //   voices.list            -> the OS TTS registry, which names the
    //                             installed language packs
    //
    // The floors say what "declared" means for each: a screen narrower than
    // 320 or a machine with no cores is a bug, not a persona.
    {"zoom.stealth.screen.width",
     []() { return StaticPrefs::zoom_stealth_screen_width(); }, 320},
    {"zoom.stealth.screen.height",
     []() { return StaticPrefs::zoom_stealth_screen_height(); }, 240},
    {"zoom.stealth.hw_concurrency",
     []() { return StaticPrefs::zoom_stealth_hw_concurrency(); }, 1},
    {"media.cubeb.force_sample_rate",
     []() {
       return static_cast<int32_t>(
           StaticPrefs::media_cubeb_force_sample_rate());
     },
     8000},
    {"zoom.stealth.audio.max_channel_count",
     []() { return StaticPrefs::zoom_stealth_audio_max_channel_count(); }, 1},
    {"zoom.stealth.audio.output_latency_ms",
     []() { return StaticPrefs::zoom_stealth_audio_output_latency_ms(); }, 1},
};

// The rasterisation parameters are checked here too, and they are the reason
// this list is worth keeping rather than trusting the callers.
// gfxDWriteFont::UpdateClearTypeVars opens with five hard-coded values -
// ClearType level 1.0, contrast 1.0, gamma 2.2, RGB geometry, DEFAULT
// rendering mode - and only then lets these prefs override them, each on a
// -1 sentinel. With the engine on and one pref missing, the compiled value
// wins in silence, which is the second source of truth engine rule 7
// forbids. It is not hypothetical: the core declares rendering_mode 5 while
// the compiled default is DWRITE_RENDERING_MODE_DEFAULT, which is 0, so the
// two answers were never even the same number.
//
// Plain Preferences rather than StaticPrefs because that is how the
// rasteriser reads them, and a gate has to check the value the code will
// actually see. Both platforms' sets are required on both platforms: a
// profile is complete or it is not, and which half the host happens to use
// is not the profile's business.
const char* const kRasterInts[] = {
    "gfx.font_rendering.cleartype_params.gamma",
    "gfx.font_rendering.cleartype_params.enhanced_contrast",
    "gfx.font_rendering.cleartype_params.cleartype_level",
    "gfx.font_rendering.cleartype_params.pixel_structure",
    "gfx.font_rendering.cleartype_params.rendering_mode",
    "gfx.font_rendering.freetype.gamma",
    "gfx.font_rendering.freetype.enhanced_contrast",
};

}  // namespace

nsTArray<StealthGateDeclaration> StealthGateDeclarationsForTests() {
  nsTArray<StealthGateDeclaration> all;
  for (const auto& d : kStrings) {
    all.AppendElement(StealthGateDeclaration{d.mName, true, 0});
  }
  for (const char* name : kRasterInts) {
    all.AppendElement(StealthGateDeclaration{name, false, 0});
  }
  for (const auto& d : kInts) {
    all.AppendElement(StealthGateDeclaration{d.mName, false, d.mFloor});
  }
  return all;
}

void StealthAssertDeclarationsComplete() {
  // Stock behaviour when the engine is off: no seed, no declarations, nothing
  // to be complete about.
  if (!StealthEngineActive()) {
    return;
  }

  // PARENT PROCESS ONLY, on first use. This is the THIRD placement and the two
  // failures behind it are the reason it is written down rather than tidied.
  //
  // Attempt 1, gfxPlatform::Init: every legitimate launch hung. On the
  // production path Playwright hands the prefs over once the process is already
  // up, so at gfx-init time they do not exist. Same timing that forced the font
  // manifest onto an environment variable.
  //
  // Attempt 2, first use with no process guard: nsScreen::GetAvailRect runs in
  // the CONTENT process, and a launch with all fifteen declarations present in
  // the profile still killed that process on the first read of
  // screen.availWidth, in a restart loop. The child's MOZ_CRASH text never
  // reached the parent's stderr, so the refusal was wrong AND invisible - the
  // worst of both. WHY those prefs read as missing in a content process is not
  // established yet; that is the open follow-up, and guessing at it here would
  // be the second mistake.
  //
  // The parent is where the check belongs regardless. Prefs travel parent to
  // child, so a complete parent is the precondition for a complete child, and
  // the parent is the process whose exit code the launcher can see. A refusal
  // the parent converts into a silent child restart is not a refusal.
  if (!XRE_IsParentProcess()) {
    return;
  }
  static Atomic<bool> sChecked(false);
  if (sChecked.exchange(true)) {
    return;
  }

  for (const auto& d : kStrings) {
    if (d.mIsEmpty()) {
      RefuseUndeclared(d.mName);
    }
  }

  for (const char* name : kRasterInts) {
    if (Preferences::GetInt(name, -1) < 0) {
      RefuseUndeclared(name);
    }
  }

  for (const auto& d : kInts) {
    if (d.mGet() < d.mFloor) {
      RefuseUndeclared(d.mName);
    }
  }

  // One scale for the whole window geometry, added 2026-11-02. The screen is
  // declared in CSS pixels and the work area and window frame in device
  // pixels, and the declaration was made at one scale. The scale a page lives
  // at is 60 / apd (LivedScale below): the window arithmetic and every CSS
  // value a page reads of a window go through it. layout.css.devPixelsPerPx is
  // the nominal scale, the one the declared Screen holds, and only what
  // Mozilla itself reads from the screen uses it (ScreenDeviceOfCss,
  // ScreenCssSize); the check below is that the nominal scale is the one the
  // declaration was made at, so that the two agree.
  // A scale that is not the one the declaration was made at (run 41325657085:
  // a 100% persona under a forced 1.5 read innerWidth 1920 inside an
  // outerWidth of 1291) is an identity no machine has, and a missing one (-1)
  // is the host's own scale. Both refuse.
  const float dpr = StaticPrefs::layout_css_devPixelsPerPx();
  const int32_t screenWidth = StaticPrefs::zoom_stealth_screen_width();
  const int32_t availDeviceWidth =
      StaticPrefs::zoom_stealth_screen_avail_device_width();
  if (!StealthScaleMatchesDeclaration(dpr, screenWidth, availDeviceWidth)) {
    StealthRefuse(
        "stealth: layout.css.devPixelsPerPx is %.4f, but the declared screen "
        "is %d CSS pixels over a %d device-pixel work area. The scale is part "
        "of the declaration (invisible_core sets it from the persona's DPR): "
        "pin screen.dpr instead of overriding the pref.",
        double(dpr), screenWidth, availDeviceWidth);
  }

#ifdef XP_WIN
  // page-02-1: with the engine on, the version of Windows is a declaration
  // like the others (STEALTHFOX_WINDOWS_VERSION). Missing or malformed refuses,
  // and the version of the host never stands in for it. A binary with no seed
  // never gets here.
  const StealthWindowsVersionReading version =
      StealthWindowsVersionOfThisProcess();
  switch (version.mState) {
    case StealthWindowsVersionState::Declared:
      break;
    case StealthWindowsVersionState::Missing:
      RefuseUndeclared("STEALTHFOX_WINDOWS_VERSION");
    case StealthWindowsVersionState::Malformed:
      if (version.mLength >= ARRAYSIZE(version.mValue)) {
        StealthRefuse(
            "stealth: STEALTHFOX_WINDOWS_VERSION is %lu characters long, not "
            "10.0.<build>.<ubr> (decimal digits, build 1 to 65535, ubr 0 to "
            "4294967295). Launch through invisible_core, which declares it "
            "for every seed, or clear zoom.stealth.fpp.hw_seed to run as "
            "stock Firefox.",
            static_cast<unsigned long>(version.mLength));
      }
      StealthRefuse(
          "stealth: STEALTHFOX_WINDOWS_VERSION is \"%s\", not "
          "10.0.<build>.<ubr> (decimal digits, build 1 to 65535, ubr 0 to "
          "4294967295). Launch through invisible_core, which declares it for "
          "every seed, or clear zoom.stealth.fpp.hw_seed to run as stock "
          "Firefox.",
          NS_ConvertUTF16toUTF8(version.mValue).get());
    case StealthWindowsVersionState::NotRunning:
      StealthRefuse(
          "stealth: STEALTHFOX_WINDOWS_VERSION declares 10.0.%u, but this "
          "process runs %lu.%lu.%lu. Every process writes the declared "
          "version at the start of wmain (toolkit/xre/StealthWindowsVersion.h); "
          "a process that runs another version did not start there.",
          static_cast<unsigned>(version.mDeclaredBuild),
          static_cast<unsigned long>(version.mMajor),
          static_cast<unsigned long>(version.mMinor),
          static_cast<unsigned long>(version.mBuild));
    case StealthWindowsVersionState::HostTooOld:
      StealthRefuse(
          "stealth: STEALTHFOX_WINDOWS_VERSION declares 10.0.%u, but this host "
          "runs Windows 10.0.%u, below 10.0.%u, the oldest Windows this browser "
          "runs on. Run on Windows 10.0.%u or later.",
          static_cast<unsigned>(version.mDeclaredBuild),
          static_cast<unsigned>(version.mHostBuild),
          static_cast<unsigned>(kStealthLowestHostBuild),
          static_cast<unsigned>(kStealthLowestHostBuild));
  }
#endif  // XP_WIN
}

bool StealthScaleMatchesDeclaration(float aDevPixelsPerPx,
                                    int32_t aScreenWidth,
                                    int32_t aAvailDeviceWidth) {
  if (!(aDevPixelsPerPx > 0.0f) || aScreenWidth <= 0 ||
      aAvailDeviceWidth <= 0) {
    return false;
  }
  // The work area spans the screen's width (the taskbar is at the bottom), so
  // the CSS width a page reads, times the scale the page lives at, is the
  // device width, give or take the rounding of a fractional CSS width (1707 x
  // 1.5 = 2560.5 for 2560). The scale lived is app-units-per-CSS-pixel over the
  // whole-number app units per device pixel, not the nominal one: at 1.75 the
  // app units per device pixel are 34 (60 / 1.75 = 34.3), the scale lived is
  // 60 / 34 = 1.7647, and 1600 reads 907 (907 x 1.7647 = 1600.6), not 914.
  const double lived = double(AppUnitsPerCSSPixel()) /
                       double(AppUnitsPerDevPixelAt(aDevPixelsPerPx));
  const double device = double(aScreenWidth) * lived;
  return std::abs(device - double(aAvailDeviceWidth)) <= 1.0;
}

void StealthOnUserPrefsRead() {
  StealthMarkUserPrefsRead();
  widget::StealthFireHostGLProbeIfStock();
  widget::StealthRefreshScreensFromDeclaration();
}

}  // namespace gfx
}  // namespace mozilla
