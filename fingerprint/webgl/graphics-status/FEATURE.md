# fingerprint/webgl/graphics-status

Category: spoof
Prefs: zoom.stealth.gfx.feature_status
Test: gfx/thebes/gtest/TestStealthGfxFeatureStatus.cpp (StealthGfxFeatureStatus.TheMeasuredRetailDeclarationsParse, EveryBrokenRuleIsRefused, WebglOpenglGatesTheWebglPathOfThisPlatform, EveryLiveFeatureAnswersFromTheDeclaration, TheDownloadedBlocklistLeavesTheProfileAlone, NoSuggestedDriverVersionWhileDeclared, ARetiredFeatureIsRefusedAndALiveOneAnswers, TheHostIsNotProbedWhileDeclared, TheHostIsProbedAsStockWhenNothingIsDeclared, NothingProbesTheHostBeforeTheProfilePrefsAreRead, TheHostProbeIsLaunchedAsSoonAsThePrefsAreReadWithTheEngineOff, TheHostProbeIsNotLaunchedWithTheEngineOnOrBeforeThePrefsAreRead on GTK); gtest filter StealthGfxFeatureStatus.*

## What it does

nsIGfxInfo::GetFeatureStatus answers every live feature from
zoom.stealth.gfx.feature_status, the statuses retail Firefox gives the
persona's real GPU on Windows 11, measured by invisible_core. Mozilla decides
them from the host's adapter, so a Windows VM or a GPU-less host loses WebGL2,
accelerated ANGLE and WebGPU. The parent and the RDD and utility processes
parse the declaration once and refuse when it is missing or malformed (every
live feature of widget/GfxInfoFeatureDefs.inc exactly once, a status retail
gives, the failure id retail gives); content and GPU processes answer from the
parent's cache. While declared the downloaded blocklist is not evaluated (it
writes host-derived gfx.blacklist.* prefs into the profile), gfx.blacklist.*
prefs do not outrank the declaration, and the suggested driver version is
empty. On GTK, WEBGL_OPENGL answers the declared WEBGL entry: there it gates
the only WebGL path, on Windows a path retail never takes. On GTK the host is
not probed for GL: glxtest is never spawned with the engine on.

## Hooks in Mozilla files

- `widget/GfxInfoBase.cpp`: our include (registration);
  `GfxInfoBase::GetFeatureStatus`, a one-line guard right after Mozilla's
  retired-feature check (a retired feature returns there; ours answers only
  live ones); `GetFeatureSuggestedDriverVersion` and
  `EvaluateDownloadedBlocklist`, guards as the first statement.
- `widget/gtk/GfxInfo.cpp`: our include (registration);
  `GfxInfo::FireGLXTestProcess`, a guard as the first statement, which also
  covers the early fire in XRE_mainStartup; `GfxInfo::GetData`, a guard right
  after `GfxInfoBase::GetData()` that fills the test type, the glxtest error,
  the adapter RAM and the display-protocol flags (the statements above it must
  still run).
- `widget/gtk/moz.build`: compiles StealthHostGLProbe.cpp beside GfxInfo, whose
  private probe it calls.

## Copy of Mozilla code

`gfxinfo-display-connection`: the two assignments of the display connection in
`GfxInfo::GetData`, which Mozilla makes after it has read glxtest; our guard
returns before that reading.

`gfx-feature-table`: the way `GetPrefNameForFeature` (`widget/GfxInfoBase.cpp`)
expands `widget/GfxInfoFeatureDefs.inc`, one macro for each kind of entry, in
`gfx/thebes/StealthGfxFeatureStatus.cpp`. The names come from the same `.inc`.

## Our own files

- `gfx/thebes/StealthGfxFeatureStatus.cpp`
- `gfx/thebes/StealthGfxFeatureStatus.h`
- `gfx/thebes/gtest/TestStealthGfxFeatureStatus.cpp`
- `widget/gtk/StealthHostGLProbe.cpp`

`platform/declaration-gate` compiles `StealthGfxFeatureStatus.cpp`, registers its
gtest (`gfx/thebes/StealthDeclarationGate.mozbuild`) and, once the preferences of
the profile are read (`StealthOnUserPrefsRead`), calls `StealthMarkUserPrefsRead`
and `StealthFireHostGLProbeIfStock`.

## Shape

chosen: hooks=8 files=3 removed=0 conflicts=0; the core writes the gfx.blacklist preferences Mozilla already reads: hooks=6 files=3 removed=0 conflicts=0; why the engine would not refuse a missing or malformed declaration.

The other shape would write gfx.blacklist.<name> and .failureid for every live feature, read by GetPrefValueForFeature (widget/GfxInfoBase.cpp), and drop the guards of GetFeatureStatus and GetFeatureSuggestedDriverVersion.
A preference that is absent or unreadable makes GetFeatureStatus go on to the data of the host.
