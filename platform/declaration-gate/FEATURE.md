# platform/declaration-gate

Category: spoof
Prefs: the gate's list of required declarations in StealthDeclarationGate.cpp
Test: gfx/thebes/gtest/TestStealthScaleDeclaration.cpp (StealthScaleDeclaration.TheScaleTheDeclarationWasMadeAt, AnyOtherScaleIsAnIdentityNoMachineHas). toolkit/xre/test/gtest/TestStealthWindowsVersionGrammar.cpp (StealthWindowsVersionGrammar.AMissingValueIsMissing, AMalformedValueIsMalformed, AVersionTheProcessDoesNotRunIsNotRunning, AVersionTheProcessRunsIsDeclared: the classification the gate refuses on; AHostBelowTheLowestDeclaredBuildIsRefused, TheOtherStatesKeepTheirRefusalOnAnyHost: the refusal of a host below the lowest declared build) and toolkit/xre/test/gtest/TestStealthWindowsVersion.cpp (StealthWindowsVersion.TheGateReadsTheDeclaredVersionAsDeclared: the reader the gate calls, with the declared variable).

## What it does

The gate refuses to run the engine when a declaration it needs is missing, so
nothing is served from a compiled default or from the host
(StealthAssertDeclarationsComplete, StealthRefuse in `gfx/2d/StealthRefuse.h`).
StealthDeclarationGate.h is the one header the rest of our code includes: the
declarations of each value live in files of the folder that owns it, and the
graphics feature decisions in `fingerprint/webgl/graphics-status`.

StealthOnUserPrefsRead is what of ours runs right after the preferences, and so
the declaration, are read: it marks them as read, fires the host GL probe of a
stock launch and asks the screen helper for its list again.

On Windows the gate also requires the declaration of the version of Windows
(STEALTHFOX_WINDOWS_VERSION, "10.0.<build>.<ubr>", platform/windows-version):
with the engine on, a variable that is missing, malformed, or well formed but
not applied to this process (RtlGetVersion says another version), and a host
whose kernel (KUSER_SHARED_DATA) is older than the lowest build the core
declares (26100), refuse with a sentence that says which of the four it is, and
the version of the host never stands in for it: the build of the kernel is read
only to refuse. It is the last check of StealthAssertDeclarationsComplete,
after the scale. A binary with no seed does not reach it.

## One scale for the window geometry

The screen is declared in CSS pixels, the work area and the window frame in
device pixels, and the page reads every CSS value through
layout.css.devPixelsPerPx. StealthAssertDeclarationsComplete refuses a scale
that is not the one the declaration was made at (screen width x scale must be
the device work-area width, within one device pixel) and a missing one (-1, the
host's own): a forced scale over a persona of another one gives an inner width
larger than the outer. The DPR is pinned in the persona (screen.dpr), never
forced through the pref.

## Hooks in Mozilla files

- `toolkit/xre/nsAppRunner.cpp`: our include (registration) and the call of
  StealthOnUserPrefsRead right after `InitializeUserPrefs` in
  `XREMain::XRE_mainRun`, the first point where the declaration is known.
- `gfx/2d/moz.build`: exports StealthRefuse.h, which gfx/2d code needs.
- `gfx/thebes/moz.build`: one `include` of StealthDeclarationGate.mozbuild.

## Our own files

- `gfx/2d/StealthRefuse.h`
- `gfx/thebes/StealthCoreOwnedDisplay.cpp`
- `gfx/thebes/StealthCoreOwnedDisplay.h`
- `gfx/thebes/StealthDeclarationGate.cpp`
- `gfx/thebes/StealthDeclarationGate.h`
- `gfx/thebes/StealthDeclarationGate.mozbuild`
- `gfx/thebes/StealthEngineActive.h`
- `gfx/thebes/gtest/StealthTestDeclarations.h`
- `gfx/thebes/gtest/TestStealthCoreOwnedDisplay.cpp`
- `gfx/thebes/gtest/TestStealthScaleDeclaration.cpp`
- `gfx/thebes/gtest/moz.build`

## Shape

chosen: hooks=4 files=3 removed=0 conflicts=0; the call made by a component of ours in the "app-startup" category: hooks=2 files=2 removed=0 conflicts=0; why it gives a different result: the order of the entries of a category is not ours to fix, and one of them starts the GFX platform.

That shape would leave toolkit/xre/nsAppRunner.cpp alone and keep only the two registrations in gfx/2d/moz.build and gfx/thebes/moz.build, the component being declared from our own files.
XREMain::XRE_mainRun says at its NS_CreateServicesFromCategory("app-startup") that the GFX platform, and with it the GPU process, is initialized by that category; until StealthOnUserPrefsRead has marked the preferences as read, the graphics decisions take the engine for active, so a launch with no seed could be decided as ours.
