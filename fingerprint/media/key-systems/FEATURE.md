# fingerprint/media/key-systems

Category: spoof
Prefs: none read directly
Test: gtest StealthPlayReadyNames.TheStatusKnowsTheWindowsNames; wrapper e2e tests/test_playready_names_answer_like_windows_e2e.py

## What it does

A retail Firefox on Windows knows the three PlayReady key systems (`com.microsoft.playready.recommendation`,
`.3000`, `.3000.clearlead`) and, when the site may not use the CDM, refuses their configuration ("Key system
configuration is not supported"). A build without the Media Foundation CDM refused the names themselves ("Key system is
unsupported"). The folder makes the names known on such a build; Mozilla's code writes the refusal.

## Hooks in Mozilla files

- `dom/media/eme/MediaKeySystemAccess.cpp` (GetKeySystemStatus (guard), include, already-hook): On a build without the Windows CDM the three PlayReady names are known and Available, as retail answers them.
- `dom/media/eme/MediaKeySystemAccessManager.cpp` (MediaKeySystemAccessManager::RequestMediaKeySystemAccess (first gate), include, already-hook): The first gate of requestMediaKeySystemAccess knows the three PlayReady names; the refusal of the configuration is written by Mozilla's code.
- `dom/media/gtest/moz.build` (UNIFIED_SOURCES, already-hook): Registration of TestStealthPlayReadyNames.cpp.

## Our own files

- `dom/media/eme/StealthPlayReadyNames.h`
- `dom/media/gtest/TestStealthPlayReadyNames.cpp`

## Shape

chosen: hooks=5 files=3 removed=1 conflicts=0; one guard that refuses the PlayReady names itself: hooks=3 files=2 removed=0 conflicts=0; why the refusal a page reads is written at the end of Firefox's own request path, which our guard would have to repeat.

The other shape is an include and one guard at the head of `MediaKeySystemAccessManager::RequestMediaKeySystemAccess` in `dom/media/eme/MediaKeySystemAccessManager.cpp` that rejects the three names, leaving `MediaKeySystemAccess.cpp` alone. Before "Key system configuration is not supported", that function and `ProvideAccess` check the empty arguments, the `media.eme.enabled` pref with its own error text, and the permission of the site, and then run `MediaKeySystemAccess::GetSupportedConfig` asynchronously. A guard at the head answers with another error, or earlier than retail, unless it copies those steps.
