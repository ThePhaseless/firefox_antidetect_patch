# network/file-drive-url

Category: other
Prefs: none
Test: TestStealthFileDriveURL.* (netwerk/test/gtest/TestStealthFileDriveURL.cpp); the wrapper e2e tests/test_a_file_url_of_a_drive_letter_e2e.py

## What it does

A `file:` URL whose path is a drive letter alone (`file:///Y:`, `//d:` against a `file:` base) is a directory: `file:///Y:/`. The retail browser on Windows reads it so, because `nsNoAuthURLParser::ParseFilePath` is compiled there; without it the other systems read the drive letter as a file name, and a page can tell with `new URL`, a link or a worker.

## Hooks in Mozilla files

- `netwerk/base/nsURLParsers.cpp` and `netwerk/base/nsURLParsers.h`: the `#if defined(XP_WIN)` around `nsNoAuthURLParser::ParseFilePath` reads `STEALTH_EVERY_SYSTEM` instead, so Mozilla's own function is compiled on every system. The header `netwerk/base/StealthFileDriveURL.h` (ours) defines the name.
- `netwerk/base/nsURLParsers.h` includes that header and `netwerk/base/moz.build` exports it (one `EXPORTS` line): without them the build does not see the name.
- The test is a file of ours, listed in our `netwerk/test/gtest/stealth.build`.

## Shape

chosen: hooks=4 files=3 removed=2 conflicts=0; rewrite the two preprocessor conditions as `#if 1`: hooks=2 files=2 removed=2 conflicts=0; why no hook form accepts a rewritten preprocessor condition, so that shape cannot be declared and checked like the other hooks.

The other shape edits the two `#if` lines of netwerk/base/nsURLParsers.cpp (nsNoAuthURLParser::ParseAfterScheme) and nsURLParsers.h
(class nsNoAuthURLParser) in place. A DEFINES entry in netwerk/base/moz.build instead is not the same result: nsURLParsers.h is exported,
and an including directory without the define would see a different class layout.
