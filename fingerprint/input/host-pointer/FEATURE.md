# fingerprint/input/host-pointer

Category: spoof
Prefs: zoom.stealth.display.core_owned
Test: the wrapper e2e tests/test_a_page_sees_no_pointer_event_before_the_first_input_on_the_hidden_display_e2e.py (the enter a mapped window gets by itself) and tests/test_a_page_hears_nothing_of_the_x_pointer_on_the_core_display_linux_e2e.py (an X pointer warped into the window, moved and warped out reaches no page); the pref reader is covered by the gtest StealthCoreOwnedDisplay.FollowsThePrefInBothStates (platform/declaration-gate)

## What it does

On the display the core started itself (`zoom.stealth.display.core_owned`, declared by the core and read by `StealthDisplayIsCoreOwned()` of platform/declaration-gate) the X server puts a pointer at the screen centre when the window maps and sends EnterNotify for it. nsWindow turns that into a mouse-enter, PresShell records the point and synthesizes a move, and every page gets trusted pointerover, pointerenter, mouseover and mouseenter at the screen centre with nobody at the mouse; retail Windows gives a page none. Our own input (Juggler) never passes through X, so on that display every crossing and motion the widget reads is host state. `StealthIgnoresHostPointer()` (`widget/gtk/StealthHostPointerGtk.h`) makes the enter, leave and motion handlers of nsWindow return before they read the event: all three or none, because an enter without its leave, or the reverse, leaves pointer state behind. Anywhere else Mozilla's handlers run unchanged.

## Hooks in Mozilla files

- `widget/gtk/nsWindow.cpp` (include of StealthHostPointerGtk.h; the head of nsWindow::OnEnterNotifyEvent, nsWindow::OnLeaveNotifyEvent and nsWindow::OnMotionNotifyEvent): GTK/Linux only. On the display the core started itself, the X server's pointer (put at the screen centre when the window maps) is host state: the three handlers return before reading the event, all three or none, so no page gets a pointer event it was not driven to. Elsewhere Mozilla's handlers run unchanged. The pref zoom.stealth.display.core_owned is owned by platform/declaration-gate.

## Our own files

- `widget/gtk/StealthHostPointerGtk.h`

## Shape

chosen: hooks=4 files=1 removed=0 conflicts=0; one guard in the shared input dispatch of the widget: hooks=2 files=1 removed=0 conflicts=0; why that dispatch also carries the mouse events the automation sends, which would be dropped with the host's.

The other shape is a single guard in `nsIWidget::DispatchInputEvent` (`widget/nsIWidget.cpp`) instead of one at the head of the enter, leave and motion handlers of `widget/gtk/nsWindow.cpp`.
`nsContentUtils::SendMouseEvent` (`dom/base/nsContentUtils.cpp`) sends synthesized mouse events through the same function, and the guard cannot tell the X server's pointer from them there.
It would also run after `OnMotionNotifyEvent` has already acted on the host pointer (window drag, resize edge cursor) and after `OnEnterNotifyEvent` has dispatched missed button releases.
