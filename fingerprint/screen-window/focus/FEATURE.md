# fingerprint/screen-window/focus

Category: spoof
Prefs: zoom.stealth.focus.ignore_os_deactivation
Test: wrapper:tests/test_focus_survives_os_deactivation_e2e.py::test_a_page_keeps_focus_when_another_session_takes_the_display

## What it does

With `zoom.stealth.focus.ignore_os_deactivation` the window keeps its
activation when the SYSTEM takes it away (another application, another
session's window on the same display) and loses it only to this session's own
windows, whose activation arrives as `WindowActivated` and lowers the window
it replaces there, with the same blur a page sees in any Firefox. Without it, a
second visible session on one display takes the focus of the first, and so does
a window opened on the host's desktop, so a page reads
`document.hasFocus()` false while nothing in its own session has moved.
`focusmanager.testmode` stops that too but also emulates every raise, and a
page can tell: `hasFocus()` turns false with no blur event.

## Hooks in Mozilla files

The deactivation hooks are in `xpfe/appshell/AppWindow.cpp`, one line each; the logic is in
`xpfe/appshell/StealthAppWindowFocus.h` (own file, header only).

- Registration: `#include "StealthAppWindowFocus.h"` in a block of ours after
  Mozilla's includes.
- Guard, first statement of `AppWindow::WindowDeactivated`:
  `if (StealthKeepsActivation()) return;`. True when the pref is set: Mozilla's
  deactivation body is skipped.
- Anchor, in `AppWindow::WindowActivated`, right after
  `RefPtr<nsFocusManager> fm = nsFocusManager::GetFocusManager()` and before
  `fm->WindowRaised(...)`: `StealthLowerActiveWindow(window, fm);`. With the
  pref set, the window that is active now (when it is another one) is lowered
  first and with its own action id: the order and the ids a page's process sees
  are those of an ordinary switch. Left to `WindowRaised`, the lowering travels
  with the raise's id, the page's process has already given up its active
  window when the deactivation arrives, and `document.hasFocus()` turns false
  with no blur event (when the session opens another page).
  It is an anchor and not a notice at the top of the function because the
  notice would run before Mozilla re-reads `mDocShell->GetWindow()` and the
  focus manager, and the lowering runs blur handlers that can close the window.

## GTK: a raised or shown window is active at once

On Windows `::SetFocus` activates the window before it returns, and showing a
dialog or top-level window activates it. On GTK the activation arrives later
from X, or never with no window manager, so a key sent right after
`window.focus()` found `document.hasFocus()` false. With the pref, the hooks in
`widget/gtk/nsWindow.cpp` (logic in `widget/gtk/StealthWindowFocusGtk.h`, own
file, header only) do as Windows does:

- Registration: `#include "StealthWindowFocusGtk.h"`; `friend struct StealthFocusAccess;` in `widget/gtk/nsWindow.h`, so the code of ours can activate the window.
- Addition, last statement of `nsWindow::Show`: `StealthFocusAtShow(...)`. With no window manager, a shown dialog or top-level window takes the focus (not a menu, a tooltip, an alert or an always-on-top window other than Document Picture-in-Picture).
- Anchor, last statement of the `Raise::Yes` branch of `nsWindow::SetFocus`: `StealthFocusAccess::ActivateAtRaise(toplevelWindow)`. A visible top-level window that is not the active one rolls the menus up and is activated there. The focus-in that X sends later finds it active already.
- Wrap of the condition in `nsWindow::OnContainerFocusOutEvent`: the late focus-out of the window that was left does not roll up the menus opened since in the new one.

Tests: `wrapper:tests/test_a_change_of_window_gives_the_focus_before_the_key_e2e.py`
(Linux: one blur and one focus per change of window, the key finds the focus, a
dropdown opened right after the change stays open; the `SetFocus` anchor and the
focus-out wrap) and `wrapper:tests/test_a_new_page_takes_the_focus_as_on_retail_e2e.py`
(the addition in `Show`).

The hook at show passes `StealthGtkWindow::StealthNoWindowManager(this)`: it is declared in
`widget/gtk/StealthGtkWindow.h` of fingerprint/screen-window/geometry, so this folder needs that one.

## Windows: the session's window is the one in front

On Windows `nsWindow::CanTakeFocus`, and the window Windows activates after one
is closed, look at the screen of the machine: with the window of another program
in front, a popup heard no focus and the opener did not take it back. With the
pref, `StealthFocusAtShow(...)` (logic in `widget/windows/StealthWindowFocusWin.h`,
own file, header only), the last statement of `nsWindow::Show` in
`widget/windows/nsWindow.cpp`, gives the focus to a window of the session when it
is shown, and to the next one when it is hidden. Registration:
`#include "StealthWindowFocusWin.h"`.

Test: `wrapper:tests/test_a_popup_is_in_front_whatever_else_is_on_the_screen_e2e.py`
(Windows, both hooks).

## Test

`wrapper:tests/test_focus_survives_os_deactivation_e2e.py::test_a_page_keeps_focus_when_another_session_takes_the_display`
(Linux, Xvfb, two sessions on one display; all three hooks). Without the guard
the first page's `hasFocus()` turns false when the second session takes the
display; without the anchor line it turns false with no blur event. Control:
pref false, `hasFocus()` is false after the second session takes the display.

## Shape

chosen: hooks=10 files=4 removed=1 conflicts=0; Firefox's own pref focusmanager.testmode, set at launch: hooks=0 files=0 removed=0 conflicts=0; why it gives a different result: testmode emulates every raise of a window in a later task, and a page reads document.hasFocus() false with no blur event.

That shape touches no Mozilla file: nsFocusManager::RaiseWindow (dom/base/nsFocusManager.cpp) would dispatch WindowRaised in a runnable instead of calling nsIWidget::SetFocus, for every raise and not only when the system takes the window away.
On Windows ::SetFocus has activated the window when it returns, so input sent right after window.focus() finds it active; the emulated raise does not, and the other places where nsFocusManager tests sTestMode stop asking the widget to move the focus.
