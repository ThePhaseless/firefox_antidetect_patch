# fingerprint/js-surface/line-endings

Category: spoof
Prefs: none (no pref, no engine gate: every build behaves like Windows)
Test: wrapper `tests/test_native_line_endings_are_windows_e2e.py::test_native_line_endings_are_windows` (Blob and selection) and
`tests/test_copied_html_is_shaped_as_on_windows_e2e.py::test_copied_html_is_shaped_as_on_windows` (the XML and HTML serializers)

## What it does

A Windows Firefox ends native lines with CRLF: `new Blob(['\n'], {endings: 'native'}).size` is 2, a selection across two blocks
stringifies with `\r\n`, and so do the `text/html` of a `dragstart` and the prolog of a serialized document. Linux Firefox gives 1 and `\n`.
The engine gives the Windows answers on every build. Each value is born in Mozilla's platform branch, taken on every build:

- `BlobSet::AppendUTF8String`: the CRLF conversion under `#if STEALTH_NATIVE_EOL_IS_CRLF` (1) where Mozilla's text has `#ifdef XP_WIN`.
- `DetermineLineBreak` (`nsPlainTextSerializer.cpp`), platform/default branch: `u"\r\n"`, the value `NS_ULINEBREAK` has on Windows.
- `nsXMLContentSerializer::Init`, platform/default branch: `"\r\n"`, the value `NS_LINEBREAK` has on Windows.

The branches for the flags that ask for CR, LF or CRLF are untouched. A `DEFINES` in `moz.build` would not do it: `XP_WIN` guards more than
these lines.

On Windows every hooked line compiles to what Mozilla's compiles to, so the tests go red without a hook only on Linux. No copy of Mozilla
code.

## Hooks in Mozilla files

Each is an include of our header and one rewritten line.

- `dom/file/BlobSet.cpp` (`StealthNativeEOL.h`): the preprocessor condition. The Blob sizes of the first test.
- `dom/serializers/nsPlainTextSerializer.cpp` (`StealthPlainTextLineBreak.h`): the literal of the default branch. The selection of the
  first test.
- `dom/serializers/nsXMLContentSerializer.cpp` (`StealthXMLLineBreak.h`): the literal of the default branch. The second test.

## Our own files

- `dom/file/StealthNativeEOL.h`
- `dom/serializers/StealthPlainTextLineBreak.h`, `dom/serializers/StealthXMLLineBreak.h`

## Shape

chosen: hooks=6 files=3 removed=3 conflicts=0; make the Windows line break of nsCRT.h apply on every build: hooks=2 files=2 removed=2 conflicts=0; why on Linux it would also change the files of the profile that the browser writes.

The other shape would make the `#if defined(XP_WIN)` of NS_LINEBREAK in xpcom/ds/nsCRT.h always true, with the hunk of BlobSet.cpp.
modules/libpref/Preferences.cpp, among others, writes its file with NS_LINEBREAK.
