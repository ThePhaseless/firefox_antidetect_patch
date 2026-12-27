# automation/docshell-attrs

Category: juggler
Prefs: none read directly
Test: wrapper:tests/test_file_chooser.py::test_without_interception_the_file_inputs_remain_normal; node `juggler/tests/docshell_settings_follow_every_local_docshell.test.mjs`

## What it does

Juggler sets one flag on a docshell, `fileInputInterceptionEnabled`, read by
`HTMLInputElement` when the file picker of an `<input>` is about to open. It is
false from construction.

## Our files

- `docshell/base/StealthDocShellAttrs.cpp`: the accessors.

## Hooks in Mozilla files

- `docshell/base/nsIDocShell.idl`: the attribute.
- `docshell/base/nsDocShell.h`: the bit-field, with a default member
  initialiser.
- `docshell/base/moz.build`: the .cpp.

## Tests

Without any of these hooks the engine does not build. The file chooser test
covers the value the flag controls, with a run where the flag is off.

## Shape

chosen: hooks=3 files=3 removed=0 conflicts=0; one pref read at the file chooser instead of a docshell attribute: hooks=0 files=0 removed=0 conflicts=0; why a pref is one value for the whole browser and the setting belongs to one context.

The other shape touches no file of this folder: the client would set a pref and the file chooser guard would read it.
InitFilePicker in dom/html/HTMLInputElement.cpp runs for the document of any tab, so with a global value a click on a file input opens no picker in the tabs of every context, including those where the client did not ask to intercept.
The observer notice file-input-picker-opening of that function cannot replace the flag either: it is sent with the picker already decided and returns nothing that stops it.
