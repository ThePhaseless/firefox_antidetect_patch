# fingerprint/input/edit-commands

Category: spoof
Prefs: none read directly (the native key bindings are off while the stealth engine is on, StealthEngineActive; the shortcut table and the second pass without the Windows-logo key are fixed in the GTK build)
Test: wrapper e2e tests/test_the_editing_keys_move_as_on_retail_windows_e2e.py (the editing keys of a text field, a textarea and an editable element against the readings of retail Firefox 159 for Windows)

## What it does

A page reads the caret, the selection and the text after a key. Three things in a Linux build of Firefox answer those keys as no Windows browser does, and each is stopped where it is born:

- The native key bindings of the toolkit: `WidgetKeyboardEvent::InitEditCommandsFor` answers with no command while the engine is on, as the Windows widget does (it has none).
- The shortcut table: `ShortcutKeyDefinitions.cpp` picks its rows by platform macro. The GTK build compiles it through `dom/events/StealthShortcutKeyDefinitions.cpp`, which reads it as a Windows build does. No row is copied, so a row Mozilla changes comes with the port.
- The shortcut lookup: a key pressed with the Windows-logo key that matches no shortcut is looked up again without it, as Windows applications do. `GlobalKeyListener.cpp` compiles that pass on GTK too.

## Hooks in Mozilla files

- `widget/WidgetEventImpl.cpp`: the include, and one line at the head of `InitEditCommandsFor`.
- `dom/events/moz.build`: one `include` of `StealthShortcutKeyDefinitions.mozbuild`, which swaps the source file on GTK.
- `dom/events/GlobalKeyListener.cpp`: the `#if` of the second pass without the Windows-logo key also takes the GTK build.

## Shape

chosen: hooks=4 files=3 removed=1 conflicts=0; compile GlobalKeyListener.cpp from a file of ours too: hooks=3 files=2 removed=0 conflicts=0; why a file of ours would repeat the includes of Mozilla's source and read them with a different define.

The other shape would drop the `#if` line in GlobalShortcutHandler::WalkHandlersAndExecute (dom/events/GlobalKeyListener.cpp) and include that source with XP_WIN defined, as dom/events/StealthShortcutKeyDefinitions.cpp does for the shortcut table.
GlobalKeyListener.cpp includes headers of the DOM and of the widgets, which would then be read as a Windows build reads them in one object only.
