# fingerprint/screen-window/popup-position

Category: spoof
Prefs: none read directly (the declared window frame comes from the core through `StealthDeclaredWindowFrame()`; the popup's position is not a pref, the engine computes it at birth)
Test: dom/events/test/gtest/TestStealthWindowGeometry.cpp (StealthWindowGeometry.UnpositionedPopupIsBornAtTheMarkupPosition, PopupWithLeftAndTopIsClampedIntoTheWorkArea, PopupClampKeepsTheWindowInsideTheWorkArea, MaximizedOpenerDoesNotStaggerAPopup, TheRealPopupFollowsTheStaggeredDeclaredPosition, TheRealPopupIsAskedForTheDeclaredPositionAndMozillasClampLeavesIt, APopupBeyondTheDeclaredScreenIsClampedOntoTheDeclaredScreen, PopupOuterSizeIsBornFromTheSizingArithmeticAtTheFourScales, PopupOuterSizeAtScale175IsTheArithmeticsValue, PopupOuterSizeWithoutAGivenSizeIsTheBornWindow, PopupOuterSizeIsAtLeast100AndAtMostTheWorkArea, ADeclaredPopupOuterSizeIsWhatTheWindowAnswers, ResizeByZeroLeavesTheDeclaredOuterAndTheRealWindow); dom/events/test/gtest/TestStealthPopupSizing.cpp (StealthPopupSizing.*: the fresh profile's size, the fresh window spec, the CSS of a device size, a fresh profile's popup and a stored window's popup as measured at the scales, one asked axis, nothing asked, the minimum of 100 and the work area as the maximum; `WhatIsKeptForAContextEndsWithTheContext`: the state kept under a browsing context id is read back and is gone once `browsing-context-discarded` is notified); wrapper `tests/test_a_popup_moves_and_resizes_as_declared_e2e.py::test_a_popup_moves_and_resizes_as_declared[1920x1080-dpr1.25]` (the declared outer size and position follow moveTo, resizeTo and resizeBy); wrapper `tests/test_the_maximized_window_frames_and_popups_read_retail_e2e.py::test_the_maximized_window_frames_and_popups_read_retail[1920x1080-dpr1.25]` (the popup position and frame at every scale), `tests/test_popup_geometry_is_the_declared_frame_e2e.py::test_a_popup_is_its_inner_size_plus_the_declared_frame` (neither left nor top); wrapper `tests/test_popup_geometry_is_the_declared_frame_e2e.py::test_a_popup_naming_only_left_reads_that_x_and_the_unpositioned_y` (only `left` given); `tests/test_popup_pages.py`; node `juggler/tests/explicit_size_flag_is_free.test.mjs` (bit of the explicit-size flag, shared with automation/window-size)

## What it does

A window a page opens is born at its declared position and with its declared outer size, both Firefox's own rule on declared inputs (not on what the host does). Retail Firefox on Windows 11 opens a popup without `left`/`top` at the markup's 4,4 device pixels (3,3 CSS at 125%, 2,2 at 200%), staggered from the other browser windows by AppWindow::StaggerPosition and clamped into the work area, while the host would put it anywhere (Windows staggers from the opener, a bare X server has no window manager at all); a popup's `screenX`/`screenY` is its REAL position (`nsGlobalWindowOuter::GetScreenXY`) unless declared, so the position a page reads is declared and the real window is asked to go there. A position the page does give is converted by `CalcSizeSpec` into desktop pixels with the opener's own CSS-to-desktop scale (a second conversion put `left=100` at `screenX` 125, 150 and 200 at the scales 1.25, 1.5 and 2), then clamped into the declared work area. Chrome callers and the engine-off case keep the stock behaviour. There is no pref for the position: the value is computed at birth.

The outer size of the popup is the sizing arithmetic on the declared frame and the fresh profile's size (`gfx::StealthPopupWindowSize`, `StealthDeclaredPopupOuterSize`): the fresh profile's window, the spec, the chrome, a minimum of 100 and the work area as the maximum, at the declared scale; the position's clamp needs it before the window is sized. A headless window is sized by Mozilla's own arithmetic on the same inputs, its frame is the declared one (fingerprint/screen-window/geometry) and the page reads its real size, as it reads the inner size. The declared position and outer size are kept together, in a table of ours in the parent process, under the id of the top browsing context (`gfx::StealthDeclaredPopup`, header `gfx/thebes/StealthDeclaredPopup.h`; the table is in `StealthWindowPlacement.cpp`). An entry ends with its context, on `browsing-context-discarded`, and a context that replaces another starts without one. They follow `moveTo`, `moveBy`, `resizeTo`, `resizeBy` and the inner-size requests (fingerprint/screen-window/geometry reads and writes them through `gfx::StealthPopupOfContext` and `gfx::StealthKeepPopup`).

The real popup window goes to the declared position, which is the same number on both sides: the headless screen is the declared screen (fingerprint/screen-window/screen) and its desktop pixel is its device pixel. Mozilla's own clamp, not a copy of ours, keeps it inside: SizeOpenedWindow clamps left and top into the work area of that screen, the declared one, right after our hook (nsWindowWatcher.cpp:2430-2452), and leaves a window the declared rule already placed inside it. The gtest `StealthWindowGeometry.TheRealPopupIsAskedForTheDeclaredPositionAndMozillasClampLeavesIt` is red until the two agree.

The logic is `StealthPlacePopupAtDefault` in `toolkit/components/windowwatcher/StealthWindowPlacement.{h,cpp}`. The file `nsWindowWatcher.cpp` also carries the hook of `automation/window-size` (the flag of an explicit popup size, `JugglerPopupChromeFlags` in `JugglerWindowSize.h`); this folder owns the file.

## Hooks in Mozilla files

All in `toolkit/components/windowwatcher/nsWindowWatcher.cpp`:

- Registration: two includes in a block of ours after `#include "ReferrerInfo.h"`: `JugglerWindowSize.h` (marker of automation/window-size) and `StealthWindowPlacement.h`.
- `nsWindowWatcher::CalculateChromeFlagsForContent`, the popup branch of the ternary: wrap-expression `mozilla::JugglerPopupChromeFlags(aFeatures, nsIWebBrowserChrome::CHROME_MINIMAL_POPUP)` around Mozilla's operand (marker of automation/window-size, comment line above as at its branch): the function ORs our bit into Mozilla's flags and follows them if Mozilla changes them. The function is inline in `JugglerWindowSize.h` of automation/window-size.
- `SizeOpenedWindow`, one anchor right after Mozilla's `bool positionSpecified = aSizeSpec.PositionSpecified();`: `mozilla::StealthPlacePopupAtDefault(aIsCallerChrome, treeOwnerAsWin, aSizeSpec, left, top, positionSpecified);`. It writes left/top only when absent and, when it placed the popup, sets `positionSpecified` through its `bool&` parameter, so the caller treats the declared position as specified; Mozilla's line is untouched. It needs `left`, `top`, `treeOwnerAsWin` and `positionSpecified`, locals of Mozilla's function, so a guard at the head of the function finds them unborn. The code between the left/top set-up and the anchor (the width/height set-up) reads and writes only width, height and the chrome sizes.

- `dom/events/test/gtest/moz.build`: registration of `TestStealthPopupSizing.cpp`.

No hook of this folder is in `CanonicalBrowsingContext`: the state is in our table.

## Our own files

- `gfx/thebes/StealthDeclaredPopup.h`: the declared position and outer size, and the two functions that read and keep them by browsing context id. It holds only `Units.h` and `Maybe.h`. The window origin of fingerprint/screen-window/geometry reads and writes through it; the real window's position and size are never read.

Port note: the anchor needs Mozilla's left/top set-up to stay before the `positionSpecified` declaration, `positionSpecified` to be declared from `aSizeSpec.PositionSpecified()`, and the statements between them to leave left, top and `positionSpecified` alone.

## Copies of Mozilla code

The arithmetic of a popup's declared position and size is in
`gfx/thebes/StealthPopupArithmetic.{h,cpp}`. It copies Mozilla's because the
originals take a live window, screen or widget, and the declared values must
exist before the window does. Each copy has its `STEALTH-MIRROR` marker and its
row in the ledger: `popup-clamp-axis`, `sizeopenedwindow-size`
(SizeOpenedWindow), `appwindow-stagger-position`, `appwindow-size-shell`,
`appwindow-saved-size`, `appwindow-specified-size` (AppWindow),
`nswindow-constrain-position`, `nsiwidget-constrain-to-bounds` (the widgets) and
`widget-css-to-device-scale` (nsIBaseWindow).

## Shape

chosen: hooks=4 files=3 removed=0 conflicts=0; a member and its accessor on CanonicalBrowsingContext: hooks=7 files=4 removed=0 conflicts=0; why it adds three lines to docshell/base/CanonicalBrowsingContext.h, a header of Mozilla's that changes often, and none of them is needed for the same result.

That shape would touch the includes, the public accessors and the members of docshell/base/CanonicalBrowsingContext.h.
A table of ours under BrowsingContext::Id(), emptied on browsing-context-discarded, keeps the same state for the same lifetime, and a context replaced in CanonicalBrowsingContext::ReplacedBy starts without it in both shapes.
