# fingerprint/screen-window/screen

Category: spoof
Prefs: zoom.stealth.screen.color_depth, zoom.stealth.screen.device_width, zoom.stealth.screen.device_height, zoom.stealth.screen.avail_device_width, zoom.stealth.screen.avail_device_height, layout.css.devPixelsPerPx
Test: gtest `StealthDeclaredScreen.*` (widget/tests/gtest/TestStealthDeclaredScreen.cpp: the engine off keeps Mozilla's screens, the primary screen is the declared one, the window.open clamp reads the declared work area, the device screen over the scale is the CSS screen, a non-positive scale keeps Mozilla's, the refresh does nothing with the engine off); wrapper:tests/test_fingerprint_surface.py::test_a_declared_screen_that_no_runner_has_is_what_the_page_reads and wrapper:tests/test_css_media_reads_the_declared_screen_and_pointer_e2e.py::test_the_device_size_media_queries_read_the_declared_screen (a page reads the declared screen; red without the hook in `ScreenManager::Refresh` and the refresh); gtest `StealthWholeMillisecondDelay.*` (widget/tests/gtest/TestStealthWholeMillisecondDelay.cpp: a delay with a fraction is rounded up to a whole millisecond, a whole one stays, a delay in the past is zero); wrapper:tests/test_the_frames_of_request_animation_frame_keep_the_declared_rhythm_e2e.py::test_the_median_frame_interval_is_one_declared_period (the frames of requestAnimationFrame keep the declared period; red without the software vsync hook); gtest `StealthSoftwareVsync.NoVsyncComesSoonerThanThePeriod` (same gtest file, Linux only: no interval between the vsyncs of a real `SoftwareVsyncSource` is shorter than its period; red without the call in `ScheduleNextVsync`. Windows waits on a clock coarser than a millisecond, where the invariant does not hold)

## What it does

The list of screens Firefox reads is the declared screen: one `Screen` built from the declared screen rectangle and work area in device pixels, the declared colour depth and the declared CSS scale. Everything that reads `ScreenManager` gets it: `screen.width`, `height`, `availWidth`, `availHeight`, `colorDepth`, `pixelDepth`, the device media queries, the clamp of `window.open`, maximize and centring. The unit between a desktop pixel and a device pixel is declared as 1, as ScreenHelperWin gives at every DPI.

`widget/StealthDeclaredScreen.cpp` holds the logic. With the engine off, or with a screen, work area, scale or depth missing, the list is Mozilla's. The platform helper builds its first list before the user prefs exist, so `StealthRefreshScreensFromDeclaration()` asks it for the list again right after they are read; the call is in `gfx::StealthOnUserPrefsRead` (platform/declaration-gate), which `toolkit/xre/nsAppRunner.cpp` calls.

The software vsync (the frame clock where no hardware vsync drives it) asks its message loop for the next frame in whole milliseconds, and the loop truncates a fraction: `gfx/thebes/StealthWholeMillisecondDelay.h` rounds the delay up, so a frame never starts before its point on the grid.

`gfx/thebes/StealthDeclaredScreenValues.{h,cpp}` reads the declared rectangles and depth for the rest of our code: the media queries, the window geometry and the gate.

## Hooks in Mozilla files

- `widget/ScreenManager.cpp`: include of `StealthDeclaredScreen.h`, and one added line at the head of `ScreenManager::Refresh(nsTArray<RefPtr<Screen>>&&)`: `aScreens = StealthDeclaredScreens(std::move(aScreens));`. Every platform helper hands its list to this function, and the content processes receive the list it keeps (`CopyScreensToRemoteRange`, `RecvRefreshScreens`), so no platform helper carries a hook.
- `gfx/thebes/SoftwareVsyncSource.cpp`: include of `StealthWholeMillisecondDelay.h`, and one added line in `ScheduleNextVsync`: `delay = StealthWholeMillisecondDelay(delay);`.
- `widget/moz.build`: `EXPORTS.mozilla.widget` and `SOURCES` of `StealthDeclaredScreen.*`; `widget/tests/gtest/moz.build`: the gtest.

`widget/headless/` and `dom/base/nsScreen.cpp` carry no hook of this folder.

## Mozilla copies

`headlessscreenhelper-ctor`: `StealthDeclaredScreens` builds its `Screen` as `HeadlessScreenHelper`'s constructor does, with declared inputs. Mozilla's constructor reads its own rectangle and cannot be called with ours.

## Native headless

A native headless launch (`-headless`), which the wrapper does not use, is not asked for its list again after the prefs are read: `HeadlessScreenHelper` hands its list to `ScreenManager::Refresh` once, and the declared screen answers it only if the declaration is read by then.

## Shape

chosen: hooks=8 files=4 removed=0 conflicts=0; the list wrapped where each platform helper hands it over: hooks=9 files=5 removed=2 conflicts=0; why every helper rewrites a line of Mozilla's and is one more place to carry, and a helper left out keeps the host's screens.

That shape would touch ScreenHelperWin::RefreshScreens in widget/windows/ScreenHelperWin.cpp and ScreenGetterGtk::AddScreen in widget/gtk/ScreenHelperGTK.cpp instead of widget/ScreenManager.cpp.
All platform helpers hand their list to ScreenManager::Refresh(nsTArray<RefPtr<Screen>>&&) in widget/ScreenManager.cpp, which keeps it and sends it to the content processes, so one added line there answers for all of them.
