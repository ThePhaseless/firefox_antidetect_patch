# automation/window-size

Category: juggler
Prefs: none read directly
Test: juggler/tests/explicit_size_flag_is_free.test.mjs (node, in the candidate's node step: the C++ and the JS side use the same bit, no CHROME_* flag of nsIWebBrowserChrome uses it); wrapper:tests/test_popup_pages.py::test_window_open_with_a_size_keeps_that_size (the call and the include)

## What it does

A popup that a page opens with window.open(url, '', 'width=500,height=400') must
report the size the page asked for. Juggler can only tell that popup from one that
gave no size if the chrome flags carry a bit for it. `JugglerPopupChromeFlags`
(an inline function of toolkit/components/windowwatcher/JugglerWindowSize.h) returns the popup flags
of Mozilla and adds that bit when the features give a size. The caller passes
Mozilla's own flags, so a change of Mozilla's popup flags is followed.

## Hooks in Mozilla files

- The call in `nsWindowWatcher::CalculateChromeFlagsForContent` (popup branch) and the include of `JugglerWindowSize.h` are in `toolkit/components/windowwatcher/nsWindowWatcher.cpp`, a file that fingerprint/screen-window/popup-position owns (one owner per Mozilla file); the call is `mozilla::JugglerPopupChromeFlags(aFeatures, nsIWebBrowserChrome::CHROME_MINIMAL_POPUP)`.

## The explicit-size flag

Juggler: the window.open features that opened this popup give a size
(width, height, innerWidth or innerHeight). Juggler then leaves the
window at that size instead of applying the context's default viewport.

The flag is ours: `kJugglerWindowExplicitSize` in JugglerWindowSize.h, read as
`JUGGLER_WINDOW_EXPLICIT_SIZE` in juggler/TargetRegistry.js, bit 1 of the chrome
flags, which nsIWebBrowserChrome leaves free. It is not declared
in nsIWebBrowserChrome.idl (where the Mozilla comment
"Two bits are free here." counted one bit that Firefox 159 gives to
CHROME_MEDIA_PIP). juggler/tests/explicit_size_flag_is_free.test.mjs checks that
both sides agree and that no CHROME_* flag uses the bit.

## Shape

chosen: hooks=2 files=1 removed=1 conflicts=0; the flag function in a source file of its own: hooks=3 files=2 removed=1 conflicts=0; why the function is a few lines that only the caller of nsWindowWatcher uses, so a header holds it.

The other shape also touches `toolkit/components/windowwatcher/moz.build` to add its source file, a second Mozilla file and a third line to carry to the next version.
