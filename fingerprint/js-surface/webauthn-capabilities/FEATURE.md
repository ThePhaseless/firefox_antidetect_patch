# fingerprint/js-surface/webauthn-capabilities

Category: spoof
Prefs: zoom.stealth.fpp.hw_seed (the engine is on)
Test: the wrapper's e2e tests/test_webauthn_capabilities_are_the_windows_ones_e2e.py (`PublicKeyCredential.getClientCapabilities()` against the record of retail Firefox for Windows)

## What it does

`PublicKeyCredential.getClientCapabilities()` answers 17 keys, and four of them
(`extension:largeBlob`, `hybridTransport`, `passkeyPlatformAuthenticator`,
`userVerifyingPlatformAuthenticator`) are constants of the build: true on Windows,
false on Linux. They say what the build can use, not what the machine has: retail
Firefox 159 for Windows answers true on a runner with no platform authenticator. A
declared machine on a Linux build answers as the Windows build. Without a seed the
build answers as Firefox.

## Hooks in Mozilla files

`dom/webauthn/PublicKeyCredential.cpp`, function `GetClientCapabilities`: in the
branch of the other systems of each of the four keys, Mozilla's `false` is wrapped
in `StealthWindowsBuildCapability(false)`. The include of our header.

There are four hooks and not one before `MaybeResolve` because each sits where a value of `GetClientCapabilities` is born; a single hook at the end would correct the values downstream of their birth.

## Our own files

`dom/webauthn/StealthWebAuthnCapabilities.h`: the answer of the build at hand, or
true when the engine is on.

## Shape

chosen: hooks=5 files=1 removed=4 conflicts=0; one hook that rewrites the answer before the promise resolves: hooks=2 files=1 removed=0 conflicts=0; why it would rewrite values after they are born.

The other shape would add one call before `promise->MaybeResolve(capabilities)` in PublicKeyCredential::GetClientCapabilities (dom/webauthn/PublicKeyCredential.cpp) and rewrite four entries, found again by their names.
The platform branches of that function would still append their own `false` entries first.
