/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthDeclarationGate.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "mozilla/AppUnits.h"
#include "mozilla/Assertions.h"
#include "mozilla/Atomics.h"
#include "mozilla/gfx/StealthRefuse.h"
#include "mozilla/Preferences.h"
#include "nsXULAppAPI.h"
#include "mozilla/StaticPrefs_layout.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "mozilla/net/StealthBranding.h"
#include "nsIFile.h"
#include "nsString.h"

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

}  // namespace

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

  const StringDeclaration kStrings[] = {
      {"zoom.stealth.fonts.manifest", []() -> bool {
         auto lock = StaticPrefs::zoom_stealth_fonts_manifest();
         return lock->IsEmpty();
       }},
      {"zoom.stealth.fonts.generics", []() -> bool {
         auto lock = StaticPrefs::zoom_stealth_fonts_generics();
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
      // The WebGL renderer and vendor, added 2026-11-01. Empty, ClientWebGLContext
      // reports the host's own GL strings.
      {"zoom.stealth.webgl.renderer", []() -> bool {
         auto lock = StaticPrefs::zoom_stealth_webgl_renderer();
         return lock->IsEmpty();
       }},
      {"zoom.stealth.webgl.vendor", []() -> bool {
         auto lock = StaticPrefs::zoom_stealth_webgl_vendor();
         return lock->IsEmpty();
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

  for (const auto& d : kStrings) {
    if (d.mIsEmpty()) {
      RefuseUndeclared(d.mName);
    }
  }

  const IntDeclaration kInts[] = {
      {"zoom.stealth.screen.taskbar_px",
       []() { return StaticPrefs::zoom_stealth_screen_taskbar_px(); }, 0},
      {"zoom.stealth.screen.color_depth",
       []() { return StaticPrefs::zoom_stealth_screen_color_depth(); }, 1},
      {"zoom.stealth.max_touch_points",
       []() { return StaticPrefs::zoom_stealth_max_touch_points(); }, 0},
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
      // The tolerance of the canvas noise's two-colour test, added 2026-10-19
      // with the single canvas function: a pixel whose neighbourhood is a
      // blend of two colours within it (text, two-colour antialiasing) is left
      // as drawn. 0 is a valid declaration; the undeclared -1 is not.
      {"zoom.stealth.canvas.edge_tolerance",
       []() { return StaticPrefs::zoom_stealth_canvas_edge_tolerance(); }, 0},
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
      // The popup's client top, added with the out-of-process frame's
      // pre-matrix origin: a popup's client area always starts below its top.
      {"zoom.stealth.screen.popup_client_top",
       []() { return StaticPrefs::zoom_stealth_screen_popup_client_top(); }, 1},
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
      {"zoom.stealth.pointer.primary",
       []() { return StaticPrefs::zoom_stealth_pointer_primary(); }, 1},
      {"zoom.stealth.pointer.all",
       []() { return StaticPrefs::zoom_stealth_pointer_all(); }, 1},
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
      //   audio.sample_rate      -> the real device rate through cubeb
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
      {"zoom.stealth.audio.sample_rate",
       []() { return StaticPrefs::zoom_stealth_audio_sample_rate(); }, 8000},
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
  static const char* const kRasterInts[] = {
      "gfx.font_rendering.cleartype_params.gamma",
      "gfx.font_rendering.cleartype_params.enhanced_contrast",
      "gfx.font_rendering.cleartype_params.cleartype_level",
      "gfx.font_rendering.cleartype_params.pixel_structure",
      "gfx.font_rendering.cleartype_params.rendering_mode",
      "gfx.font_rendering.freetype.gamma",
      "gfx.font_rendering.freetype.enhanced_contrast",
  };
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
  // pixels; the page reads every CSS value through layout.css.devPixelsPerPx.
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
}

bool StealthScaleMatchesDeclaration(float aDevPixelsPerPx,
                                    int32_t aScreenWidth,
                                    int32_t aAvailDeviceWidth) {
  if (!(aDevPixelsPerPx > 0.0f) || aScreenWidth <= 0 ||
      aAvailDeviceWidth <= 0) {
    return false;
  }
  // The work area spans the screen's width (the taskbar is at the bottom), so
  // the CSS width times the scale is the device width, give or take the
  // rounding of a fractional CSS width (1707 x 1.5 = 2560.5 for 2560).
  const double device = double(aScreenWidth) * double(aDevPixelsPerPx);
  return std::abs(device - double(aAvailDeviceWidth)) <= 1.0;
}

Maybe<StealthWindowFrame> StealthDeclaredWindowFrame() {
  if (!StealthEngineActive()) {
    // Stock Firefox. Not an incomplete declaration, the absence of one.
    return Nothing();
  }
  const StealthWindowFrame frame{
      StaticPrefs::zoom_stealth_screen_frame_border(),
      StaticPrefs::zoom_stealth_screen_maximized_ui(),
      StaticPrefs::zoom_stealth_screen_popup_ui(),
      StaticPrefs::zoom_stealth_screen_popup_client_top()};
  if (frame.mBorder < 0 || frame.mMaximizedUi < 1 || frame.mPopupUi < 1 ||
      frame.mPopupClientTop < 1) {
    // Unreachable in practice: the gate refuses at launch in the parent, so a
    // process that is serving pages has these. Kept as a refusal rather than a
    // fallback, because the day it becomes reachable the right behaviour is
    // still to stop, not to answer with the machine's real window.
    StealthAssertDeclarationsComplete();
    return Nothing();
  }
  return Some(frame);
}

Maybe<LayoutDeviceIntRect> StealthDeclaredAvailDeviceRect() {
  const Maybe<StealthWindowFrame> frame = StealthDeclaredWindowFrame();
  if (frame.isNothing()) {
    return Nothing();
  }
  const int32_t w = StaticPrefs::zoom_stealth_screen_avail_device_width();
  const int32_t h = StaticPrefs::zoom_stealth_screen_avail_device_height();
  if (w < 320 || h < 240) {
    StealthAssertDeclarationsComplete();
    return Nothing();
  }
  return Some(LayoutDeviceIntRect(0, 0, w, h));
}

Maybe<LayoutDeviceIntRect> StealthDeclaredScreenDeviceRect() {
  if (!StealthEngineActive()) {
    return Nothing();
  }
  const int32_t w = StaticPrefs::zoom_stealth_screen_device_width();
  const int32_t h = StaticPrefs::zoom_stealth_screen_device_height();
  if (w < 320 || h < 240) {
    StealthAssertDeclarationsComplete();
    return Nothing();
  }
  return Some(LayoutDeviceIntRect(0, 0, w, h));
}

StealthFreshProfile StealthFreshProfileSize(const CSSIntSize& aAvailCss) {
  // browser-init.js:129-135. The attribute is the double min(avail * 0.9,
  // target), and Firefox reads an attribute as an integer.
  constexpr double kTargetWidth = 1280;
  constexpr double kTargetHeight = 1040;
  const double width = std::min(double(aAvailCss.width) * 0.9, kTargetWidth);
  const double height = std::min(double(aAvailCss.height) * 0.9, kTargetHeight);
  return StealthFreshProfile{CSSIntSize(int32_t(width), int32_t(height)),
                             width < kTargetWidth && height < kTargetHeight};
}

LayoutDeviceIntMargin StealthDeclaredClientToWindowMargin(
    const StealthWindowFrame& aFrame, bool aCustomTitlebar) {
  // LayoutDeviceIntMargin is (top, right, bottom, left).
  return LayoutDeviceIntMargin(aCustomTitlebar ? 0 : aFrame.mPopupClientTop,
                               aFrame.mBorder, aFrame.mBorder, aFrame.mBorder);
}

LayoutDeviceIntMargin StealthDeclaredMaximizedClientToWindowMargin(
    const StealthWindowFrame& aFrame, bool aCustomTitlebar) {
  // The window is a border off the screen on every side, so a window with a
  // custom titlebar has the border on top too; a popup keeps its caption.
  return LayoutDeviceIntMargin(
      aCustomTitlebar ? aFrame.mBorder : aFrame.mPopupClientTop, aFrame.mBorder,
      aFrame.mBorder, aFrame.mBorder);
}

Maybe<LayoutDeviceIntRect> StealthDeclaredMaximizedWindow() {
  const Maybe<StealthWindowFrame> frame = StealthDeclaredWindowFrame();
  if (frame.isNothing()) {
    return Nothing();
  }
  const int32_t w = StaticPrefs::zoom_stealth_screen_avail_device_width();
  const int32_t h = StaticPrefs::zoom_stealth_screen_avail_device_height();
  if (w < 320 || h < 240) {
    StealthAssertDeclarationsComplete();
    return Nothing();
  }
  const int32_t b = frame->mBorder;
  const LayoutDeviceIntPoint topLeft = StealthMaximizedWindowTopLeft(*frame);
  return Some(LayoutDeviceIntRect(topLeft.x, topLeft.y, w + 2 * b, h + 2 * b));
}

LayoutDeviceIntPoint StealthMaximizedWindowTopLeft(
    const StealthWindowFrame& aFrame) {
  return LayoutDeviceIntPoint(-aFrame.mBorder, -aFrame.mBorder);
}

LayoutDeviceIntPoint StealthDeclaredContentOrigin(
    const StealthWindowFrame& aFrame,
    const Maybe<LayoutDeviceIntPoint>& aPopupWindowOrigin, bool aFullscreen) {
  // A fullscreen window's content is the screen; the maximized window's
  // starts at the screen's left edge, the UI height below its top; a popup's
  // starts a border in and the popup UI down from wherever the popup really is.
  return aFullscreen ? LayoutDeviceIntPoint(0, 0)
         : aPopupWindowOrigin
             ? *aPopupWindowOrigin +
                   LayoutDeviceIntPoint(aFrame.mBorder, aFrame.mPopupUi)
             : LayoutDeviceIntPoint(0, aFrame.mMaximizedUi);
}

LayoutDeviceIntPoint StealthDeclaredClientOrigin(
    const StealthWindowFrame& aFrame,
    const Maybe<LayoutDeviceIntPoint>& aPopupWindowOrigin, bool aFullscreen) {
  if (aFullscreen) {
    return LayoutDeviceIntPoint(0, 0);
  }
  if (aPopupWindowOrigin) {
    return *aPopupWindowOrigin +
           LayoutDeviceIntPoint(aFrame.mBorder, aFrame.mPopupClientTop);
  }
  return StealthMaximizedWindowTopLeft(aFrame) +
         LayoutDeviceIntPoint(aFrame.mBorder, aFrame.mBorder);
}

int32_t StealthClampPopupAxis(int32_t aPosition, int32_t aWindowSize,
                              int32_t aAvailStart, int32_t aAvailEnd) {
  // nsWindowWatcher.cpp:2434-2452, the same order: the end first, then the
  // start, so a window larger than the work area keeps its start on screen.
  int32_t position = aPosition;
  if (int64_t(position) + int64_t(aWindowSize) > int64_t(aAvailEnd)) {
    position = aAvailEnd - aWindowSize;
  }
  if (position < aAvailStart) {
    position = aAvailStart;
  }
  return position;
}

LayoutDeviceIntPoint StealthStaggerPopupPosition(
    const LayoutDeviceIntPoint& aStart, float aScale,
    Span<const LayoutDeviceIntPoint> aOthers,
    const LayoutDeviceIntSize& aWindowSize, const LayoutDeviceIntRect& aAvail) {
  // AppWindow::StaggerPosition (AppWindow.cpp:1347-1470). The constants are
  // CSS pixels turned into device pixels with the screen's scale
  // (AppWindow.cpp:1389-1390); the window's size is the CSS size LoadPositionFromXUL
  // gives it (AppWindow.cpp:1143-1153, 1392-1393), turned back with the same scale.
  const int32_t kOffset =
      std::lround(float(kStealthPopupStaggerOffsetCss) * aScale);
  const int32_t kSlop =
      std::lround(float(kStealthPopupStaggerSlopCss) * aScale);
  if (kOffset < 1) {
    // Firefox would never leave its loop; no declared scale gets here.
    return aStart;
  }
  const int32_t specWidth = std::lround(
      float(std::lround(float(aWindowSize.width) / aScale)) * aScale);
  const int32_t specHeight = std::lround(
      float(std::lround(float(aWindowSize.height) / aScale)) * aScale);

  int32_t x = aStart.x;
  int32_t y = aStart.y;
  int bouncedX = 0;  // bounced off the vertical edge of the screen
  int bouncedY = 0;  // bounced off the horizontal edge
  bool keepTrying;
  // Firefox's loop ends by its bounces; the count only bounds a work area too
  // small for the window.
  int guard = 10000;
  do {
    keepTrying = false;
    for (const LayoutDeviceIntPoint& other : aOthers) {
      if (std::abs(other.x - x) <= kSlop && std::abs(other.y - y) <= kSlop) {
        // Collision: offset and start over.
        if (bouncedX & 0x1) {
          x -= kOffset;
        } else {
          x += kOffset;
        }
        y += kOffset;

        // Moving right and past the edge: bounce.
        if (!(bouncedX & 0x1) && (x + specWidth) > aAvail.XMost()) {
          x = aAvail.XMost() - specWidth;
          ++bouncedX;
        }
        // Moving left and past the edge: bounce.
        if ((bouncedX & 0x1) && x < aAvail.X()) {
          x = aAvail.X();
          ++bouncedX;
        }
        // At the bottom: back to the top.
        if (y + specHeight > aAvail.YMost()) {
          y = aAvail.Y();
          ++bouncedY;
        }
        keepTrying = bouncedX < 2 || bouncedY == 0;
        break;
      }
    }
  } while (keepTrying && --guard > 0);
  return LayoutDeviceIntPoint(x, y);
}

LayoutDeviceIntPoint StealthConstrainPopupPosition(
    const LayoutDeviceIntPoint& aPoint, const LayoutDeviceIntSize& aWindowSize,
    const LayoutDeviceIntRect& aAvail, int32_t aBorder) {
  // nsWindow::ConstrainPosition (nsWindow.cpp:2318-2381): a window at (0, 0)
  // is left alone; the work area is inflated by the resize border on the
  // left, right and bottom; ConstrainPositionToBounds (nsIWidget.cpp:1724-1755)
  // keeps the window in it, the end first and then the start.
  if (aPoint.x == 0 && aPoint.y == 0) {
    return aPoint;
  }
  const LayoutDeviceIntRect screen(aAvail.X() - aBorder, aAvail.Y(),
                                   aAvail.Width() + 2 * aBorder,
                                   aAvail.Height() + aBorder);
  const int32_t width = std::max(aWindowSize.width, 1);
  const int32_t height = std::max(aWindowSize.height, 1);
  const int32_t maxX = screen.XMost() - width;
  const int32_t maxY = screen.YMost() - height;
  LayoutDeviceIntPoint point = aPoint;
  if (point.x >= maxX) {
    point.x = maxX;
  }
  if (point.x < screen.X()) {
    point.x = screen.X();
  }
  if (point.y >= maxY) {
    point.y = maxY;
  }
  if (point.y < screen.Y()) {
    point.y = screen.Y();
  }
  return point;
}

bool StealthPopupOpensMaximized(const StealthPopupRequest& aRequest) {
  return aRequest.mLeft.isNothing() && aRequest.mTop.isNothing() &&
         aRequest.mWidth.isNothing() && aRequest.mHeight.isNothing();
}

LayoutDeviceIntSize StealthDeclaredPopupOuterSize(
    const StealthPopupRequest& aRequest, const StealthWindowFrame& aFrame,
    const LayoutDeviceIntRect& aAvail, float aScale) {
  // The maximized window: the work area and a border on each side.
  if (StealthPopupOpensMaximized(aRequest)) {
    return LayoutDeviceIntSize(aAvail.Width() + 2 * aFrame.mBorder,
                               aAvail.Height() + 2 * aFrame.mBorder);
  }
  // The work area in CSS pixels, as screen.availWidth/availHeight answer it.
  const CSSIntSize availCss(int32_t(std::lround(float(aAvail.Width()) / aScale)),
                            int32_t(std::lround(float(aAvail.Height()) / aScale)));
  const LayoutDeviceIntMargin margin =
      StealthDeclaredClientToWindowMargin(aFrame, false);
  StealthPopupSizingInput input;
  input.mScale = aScale;
  input.mAvailCss = availCss;
  input.mNonClient =
      LayoutDeviceIntSize(margin.LeftRight(), margin.TopBottom());
  // The popup's toolbar: from the client top to the content top.
  input.mToolbar =
      LayoutDeviceIntSize(0, aFrame.mPopupUi - aFrame.mPopupClientTop);
  // A popup is born from the window store, which a maximized main window
  // filled with its restored size (StealthStoredWindowOuterSize).
  const LayoutDeviceIntMargin mainMargin =
      StealthDeclaredClientToWindowMargin(aFrame, true);
  input.mSpec = StealthStoredWindowOuterSize(
      availCss, LayoutDeviceIntSize(mainMargin.LeftRight(), mainMargin.TopBottom()),
      aScale);

  // An inner size is the model's. An outer size is the window itself
  // (SizeOpenedWindow sets it as it is): at least 100 and at most the work
  // area, rounded to device pixels.
  StealthPopupAsk ask;
  if (aRequest.mWidth && aRequest.mWidthIsInner) {
    ask.mWidth = aRequest.mWidth;
  }
  if (aRequest.mHeight && aRequest.mHeightIsInner) {
    ask.mHeight = aRequest.mHeight;
  }
  const StealthPopupSizing sizing = StealthPopupWindowSize(input, ask);
  const auto outer = [&](const Maybe<int32_t>& aGiven, bool aInner,
                         int32_t aModel, int32_t aAvailCss) {
    if (!aGiven || aInner) {
      return aModel;
    }
    const int32_t css =
        std::min(std::max(*aGiven, kStealthPopupMinContentCss), aAvailCss);
    return int32_t(std::floor(double(css) * double(aScale) + 0.5));
  };
  return LayoutDeviceIntSize(
      outer(aRequest.mWidth, aRequest.mWidthIsInner, sizing.mWindow.width,
            availCss.width),
      outer(aRequest.mHeight, aRequest.mHeightIsInner, sizing.mWindow.height,
            availCss.height));
}

namespace {

// R(x), the rounding of Gecko's NSToIntRound.
int32_t RoundHalfUp(double aValue) {
  return int32_t(std::floor(aValue + 0.5));
}

int32_t AppUnitsPerDevPixelAt(float aScale) {
  return std::max(1, int32_t(std::lround(float(AppUnitsPerCSSPixel()) / aScale)));
}

}  // namespace

int32_t StealthCssOfDevice(int32_t aDevice, float aScale) {
  return RoundHalfUp(double(aDevice) * double(AppUnitsPerDevPixelAt(aScale)) /
                     double(AppUnitsPerCSSPixel()));
}

CSSIntSize StealthFreshPopupSpec(const CSSIntSize& aAttribute,
                                 const LayoutDeviceIntSize& aNonClient,
                                 float aScale) {
  return CSSIntSize(
      aAttribute.width + RoundHalfUp(double(aNonClient.width) / double(aScale)),
      aAttribute.height +
          RoundHalfUp(double(aNonClient.height) / double(aScale)));
}

CSSIntSize StealthStoredWindowOuterSize(const CSSIntSize& aAvailCss,
                                        const LayoutDeviceIntSize& aNonClient,
                                        float aScale) {
  // The window browser-init sizes (the attribute is the client size, so the
  // outer size is the attribute plus the rounded frame), in device pixels; what
  // is stored is its outer size without the frame, turned into CSS pixels, and
  // the rounded frame added again.
  const CSSIntSize spec = StealthFreshPopupSpec(
      StealthFreshProfileSize(aAvailCss).mSize, aNonClient, aScale);
  const auto stored = [&](int32_t aSpec, int32_t aNonClientDevice) {
    const int32_t window = RoundHalfUp(double(aSpec) * double(aScale));
    return StealthCssOfDevice(window - aNonClientDevice, aScale) +
           RoundHalfUp(double(aNonClientDevice) / double(aScale));
  };
  return CSSIntSize(stored(spec.width, aNonClient.width),
                    stored(spec.height, aNonClient.height));
}

Maybe<StealthStoredWindow> StealthStoredMainWindow() {
  if (!StealthEngineActive()) {
    return Nothing();
  }
  const Maybe<StealthWindowFrame> frame = StealthDeclaredWindowFrame();
  const Maybe<LayoutDeviceIntRect> avail = StealthDeclaredAvailDeviceRect();
  const float scale = StaticPrefs::layout_css_devPixelsPerPx();
  if (frame.isNothing() || avail.isNothing() || !(scale > 0.0f)) {
    return Nothing();
  }
  const CSSIntSize availCss(int32_t(std::lround(float(avail->Width()) / scale)),
                            int32_t(std::lround(float(avail->Height()) / scale)));
  const LayoutDeviceIntMargin margin =
      StealthDeclaredClientToWindowMargin(*frame, true);
  return Some(StealthStoredWindow{
      StealthStoredWindowOuterSize(
          availCss, LayoutDeviceIntSize(margin.LeftRight(), margin.TopBottom()),
          scale),
      kStealthPopupXulPosition, kStealthPopupXulPosition});
}

StealthPopupSizing StealthPopupWindowSize(const StealthPopupSizingInput& aInput,
                                          const StealthPopupAsk& aAsk) {
  const double scale = double(aInput.mScale);
  // One axis. aSpec and aAvail are CSS pixels, aNonClient and aToolbar device
  // pixels; aBoth says whether both axes were asked.
  struct Axis {
    int32_t mWindow;
    int32_t mContent;
  };
  const auto axis = [&](const Maybe<int32_t>& aAsked, int32_t aSpec,
                        int32_t aAvail, int32_t aNonClient, int32_t aToolbar,
                        bool aBoth) -> Axis {
    const int32_t w0 = RoundHalfUp(double(std::min(aSpec, aAvail)) * scale);
    const int32_t c0 = w0 - aNonClient - aToolbar;
    if (!aAsked) {
      return Axis{w0, c0};
    }
    // The chrome in CSS pixels, each term rounded on its own.
    const int32_t ch =
        StealthCssOfDevice(w0, aInput.mScale) -
        StealthCssOfDevice(c0, aInput.mScale);
    // SizeOpenedWindow: at least 100, and no more than the work area leaves.
    int32_t asked = std::max(*aAsked, kStealthPopupMinContentCss);
    if (asked + ch > aAvail) {
      asked = aAvail - ch;
    }
    if (!aBoth) {
      const int32_t window = RoundHalfUp(double(asked + ch) * scale);
      return Axis{window, window - aNonClient - aToolbar};
    }
    const int32_t e =
        RoundHalfUp(double(StealthCssOfDevice(c0, aInput.mScale)) * scale);
    const int32_t askedDevice = RoundHalfUp(double(asked) * scale);
    return Axis{w0 + askedDevice - e, askedDevice + c0 - e};
  };
  const bool both = aAsk.mWidth && aAsk.mHeight;
  const Axis x = axis(aAsk.mWidth, aInput.mSpec.width, aInput.mAvailCss.width,
                      aInput.mNonClient.width, aInput.mToolbar.width, both);
  const Axis y = axis(aAsk.mHeight, aInput.mSpec.height, aInput.mAvailCss.height,
                      aInput.mNonClient.height, aInput.mToolbar.height, both);
  return StealthPopupSizing{LayoutDeviceIntSize(x.mWindow, y.mWindow),
                            LayoutDeviceIntSize(x.mContent, y.mContent)};
}

LayoutDeviceIntSize StealthRequestedOuterSize(
    const StealthOuterRequest& aRequest,
    const LayoutDeviceIntSize& aDeclaredOuter) {
  return LayoutDeviceIntSize(aRequest.mWidth.valueOr(aDeclaredOuter.width),
                             aRequest.mHeight.valueOr(aDeclaredOuter.height));
}

LayoutDeviceIntSize StealthOuterSizeAfterInnerRequest(
    const StealthOuterRequest& aInnerRequest,
    const LayoutDeviceIntSize& aDeclaredOuter,
    const LayoutDeviceIntSize& aTopInner) {
  // The inner size is the same on both sides, so the declared window grows by
  // what the inner size grows by and keeps its declared frame.
  return LayoutDeviceIntSize(
      aDeclaredOuter.width +
          (aInnerRequest.mWidth ? *aInnerRequest.mWidth - aTopInner.width : 0),
      aDeclaredOuter.height +
          (aInnerRequest.mHeight ? *aInnerRequest.mHeight - aTopInner.height
                                 : 0));
}

LayoutDeviceIntPoint StealthDeclaredPopupPosition(
    const StealthPopupRequest& aRequest, const StealthWindowFrame& aFrame,
    const LayoutDeviceIntRect& aAvail, float aScale,
    Span<const LayoutDeviceIntPoint> aOthers) {
  const int32_t border = aFrame.mBorder;
  if (StealthPopupOpensMaximized(aRequest)) {
    return StealthMaximizedWindowTopLeft(aFrame);
  }
  const LayoutDeviceIntSize initial(kStealthPopupInitialWidth,
                                    kStealthPopupInitialHeight);

  // Where the window is when the page's features reach SizeOpenedWindow: the
  // markup's position, staggered, constrained (LoadPositionFromXUL).
  const LayoutDeviceIntPoint base = StealthConstrainPopupPosition(
      StealthStaggerPopupPosition(
          LayoutDeviceIntPoint(kStealthPopupXulPosition,
                               kStealthPopupXulPosition),
          aScale, aOthers, initial, aAvail),
      initial, aAvail, border);

  // The window's size, as SizeOpenedWindow sizes it.
  const LayoutDeviceIntSize window =
      StealthDeclaredPopupOuterSize(aRequest, aFrame, aAvail, aScale);
  const int32_t windowWidth = window.width;
  const int32_t windowHeight = window.height;

  return LayoutDeviceIntPoint(
      StealthClampPopupAxis(aRequest.mLeft ? *aRequest.mLeft : base.x.value,
                            windowWidth, aAvail.X(), aAvail.XMost()),
      StealthClampPopupAxis(aRequest.mTop ? *aRequest.mTop : base.y.value,
                            windowHeight, aAvail.Y(), aAvail.YMost()));
}

DesktopIntPoint StealthRealPopupPosition(
    const LayoutDeviceIntPoint& aDeclared) {
  // The identity: a real window's desktop to device scale is 1 (the gtest
  // ARealWindowsDesktopPixelIsItsDevicePixel... holds it).
  return DesktopIntPoint(aDeclared.x.value, aDeclared.y.value);
}

bool StealthOuterSizeIsDeclared(const LayoutDeviceIntSize& aRealOuter) {
  return aRealOuter.width != 0 || aRealOuter.height != 0;
}

StealthDeclaredDimensions StealthDeclaredWindowDimensions(
    const StealthWindowFrame& aFrame, const LayoutDeviceIntRect& aMaximized,
    const LayoutDeviceIntSize& aScreen, const StealthDeclaredWindowState& aState) {
  // f(0x0) = 0x0: a window that has no size yet stays empty, with no offsets.
  if (!StealthOuterSizeIsDeclared(aState.mRealOuter)) {
    return StealthDeclaredDimensions{};
  }
  // The popup's position: declared at birth (StealthPlacePopup stores it for
  // every popup whose window it can see), or, as a guard, Firefox's own
  // markup position with no other window to stagger from. Never a position
  // that anything real decided.
  const Maybe<LayoutDeviceIntPoint> popup =
      aState.mPopup
          ? Some(aState.mPopupPosition.valueOr(LayoutDeviceIntPoint(
                kStealthPopupXulPosition, kStealthPopupXulPosition)))
          : Nothing();
  const LayoutDeviceIntPoint client =
      StealthDeclaredClientOrigin(aFrame, popup, aState.mFullscreen);
  const LayoutDeviceIntPoint content =
      StealthDeclaredContentOrigin(aFrame, popup, aState.mFullscreen);
  LayoutDeviceIntRect rect;
  if (aState.mFullscreen) {
    rect = LayoutDeviceIntRect(LayoutDeviceIntPoint(0, 0), aScreen);
  } else if (popup) {
    // The outer size declared at birth (StealthDeclaredPopupOuterSize), or, as
    // a guard, the top's inner size plus the declared frame.
    rect = LayoutDeviceIntRect(
        *popup, aState.mPopupOuter.valueOr(
                    aState.mTopInner +
                    LayoutDeviceIntSize(2 * aFrame.mBorder,
                                        aFrame.mPopupUi + aFrame.mBorder)));
  } else {
    rect = aMaximized;
  }
  return StealthDeclaredDimensions{
      rect, client - rect.TopLeft(),
      aState.mBridged ? LayoutDeviceIntPoint() : content - client};
}

Maybe<StealthDeclaredDimensions> StealthDeclaredWindowDimensionsNow(
    const CSSToLayoutDeviceScale& aScale, const StealthDeclaredWindowState& aState) {
  const Maybe<StealthWindowFrame> frame = StealthDeclaredWindowFrame();
  if (frame.isNothing()) {
    return Nothing();
  }
  // The same guard StealthOuterSize had: a declaration that is incomplete
  // refuses here, before a value is handed back.
  StealthAssertDeclarationsComplete();
  const Maybe<LayoutDeviceIntRect> maximized = StealthDeclaredMaximizedWindow();
  const Maybe<CSSIntRect> screen = StealthDeclaredScreenRect();
  if (maximized.isNothing() || screen.isNothing()) {
    // Unreachable: the gate refuses at launch without the declaration.
    return Nothing();
  }
  return Some(StealthDeclaredWindowDimensions(
      *frame, *maximized,
      RoundedToInt(CSSSize(screen->width, screen->height) * aScale), aState));
}

StealthOuterRequest StealthRealOuterRequest(
    const StealthOuterRequest& aRequest, const LayoutDeviceIntRect& aDeclared,
    const LayoutDeviceIntRect& aReal) {
  const auto toReal = [](const Maybe<int32_t>& aValue, int32_t aDeclaredValue,
                         int32_t aRealValue) -> Maybe<int32_t> {
    return aValue ? Some(aRealValue + (*aValue - aDeclaredValue)) : Nothing();
  };
  return StealthOuterRequest{
      toReal(aRequest.mX, aDeclared.x, aReal.x),
      toReal(aRequest.mY, aDeclared.y, aReal.y),
      toReal(aRequest.mWidth, aDeclared.width, aReal.width),
      toReal(aRequest.mHeight, aDeclared.height, aReal.height)};
}

Maybe<LayoutDeviceIntPoint> StealthRequestedPosition(
    const StealthOuterRequest& aRequest,
    const LayoutDeviceIntPoint& aDeclaredPosition) {
  if (!aRequest.mX && !aRequest.mY) {
    return Nothing();
  }
  return Some(LayoutDeviceIntPoint(aRequest.mX.valueOr(aDeclaredPosition.x),
                                   aRequest.mY.valueOr(aDeclaredPosition.y)));
}

int32_t StealthDeclaredPixelDepth() {
  const int32_t declared = StaticPrefs::zoom_stealth_screen_color_depth();
  return declared > 0 ? declared : 0;
}

Maybe<CSSIntRect> StealthDeclaredScreenRect() {
  const int32_t w = StaticPrefs::zoom_stealth_screen_width();
  const int32_t h = StaticPrefs::zoom_stealth_screen_height();
  if (w > 0 && h > 0) {
    return Some(CSSIntRect(0, 0, w, h));
  }
  return Nothing();
}

}  // namespace gfx
}  // namespace mozilla
