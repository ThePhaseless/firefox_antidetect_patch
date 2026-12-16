# fingerprint/screen-window/screen

Category: spoof
Prefs: zoom.stealth.screen.color_depth, zoom.stealth.screen.height, zoom.stealth.screen.taskbar_px, zoom.stealth.screen.width
Test: gtest `StealthHeadlessScreen.*` (widget/tests/gtest/TestStealthHeadlessScreen.cpp: the engine off answers Mozilla's values, the declared screen is the screen the helper builds, the three answers are the declared values, a non-positive scale keeps Mozilla's, the device screen over the scale is the CSS screen, the rebuild does nothing with the engine off); wrapper:tests/test_fingerprint_surface.py::test_pin_screen_width_lands_in_screen_object, wrapper:tests/test_fingerprint_surface.py::test_fpjs_screen_color_depth_realistic, wrapper:tests/test_fingerprint_surface.py::test_a_declared_screen_that_no_runner_has_is_what_the_page_reads, wrapper:tests/test_fingerprint_surface.py::test_the_inner_size_of_the_top_is_synced_with_the_engine_active_and_not_without

## What it does

`screen.pixelDepth`, `screen.width`/`height` and `screen.availWidth`/`availHeight` are the values the core declares (`zoom.stealth.screen.*`), not the host's; the available height is the declared height minus `zoom.stealth.screen.taskbar_px`.

The headless screen is the declared screen too. `HeadlessScreenHelper` builds its one `Screen` from the screen rectangle, the work area and the CSS scale, and each of the three is answered by `StealthHeadlessScreenRect`, `StealthHeadlessAvailRect` and `StealthHeadlessScale` (`widget/headless/StealthHeadlessScreen.{h,cpp}`) in device pixels, as the core declares them; the contents scale from desktop pixels to device pixels stays 1, as Mozilla's headless screen has it, so a headless window's position and size are the same number in both. The screen is first built by `nsAppShell::Init`, before the user prefs and so the declaration exist, and never again: `StealthRebuildHeadlessScreen()` installs a `StealthHeadlessScreenHelper` right after the user prefs are read and before anything has read the screen (a graphics platform, a content process, a window; asserted), and does nothing for a non-headless run, a content process or the engine off, where Mozilla's helper stays. `widget/headless/HeadlessScreenHelper.cpp` is the tag's.

The declared values come from `gfx::StealthDeclaredPixelDepth`, `gfx::StealthDeclaredScreenRect` and `gfx::StealthDeclaredAvailRect` (own files of another folder: `gfx/thebes/StealthDeclarationGate.h/.cpp`; they return nothing when the engine is off, so a bare binary is stock Firefox).

## Hooks in Mozilla files

`toolkit/xre/nsAppRunner.cpp`:
- registration: `#include "mozilla/widget/StealthHeadlessScreen.h"` in a block of ours after Mozilla's includes.
- anchor in `XREMain::XRE_mainRun`: `mozilla::widget::StealthRebuildHeadlessScreen();` right after `mDirProvider.InitializeUserPrefs();` (`anchor` and `why` in HOOKS.json: the rebuild runs after the user prefs are read and before any screen consumer, a point in the middle of the function with no entry or expression to guard or wrap).

`widget/headless/moz.build`: `EXPORTS.mozilla.widget += ["StealthHeadlessScreen.h"]` and `UNIFIED_SOURCES += ["StealthHeadlessScreen.cpp"]`; `widget/tests/gtest/moz.build`: `TestStealthHeadlessScreen.cpp`.

`dom/base/nsScreen.cpp`:
- include of `StealthDeclarationGate.h` in a block of ours after Mozilla's includes (registration).
- first statement of `nsScreen::PixelDepth`, `nsScreen::GetRect`, `nsScreen::GetAvailRect`: guard `if (auto declared = gfx::StealthDeclared...()) return ...;`. The declaration of the local in the condition is part of the one line (no `&&`, no ternary); the answer is ours, so Mozilla's code below stays untouched.

