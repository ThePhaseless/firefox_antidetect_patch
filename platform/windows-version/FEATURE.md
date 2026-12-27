# platform/windows-version

Category: platform
Prefs: none read directly (the declaration is the environment variable STEALTHFOX_WINDOWS_VERSION, "10.0.<build>.<ubr>", written by the core at launch)
Test: gtest StealthWindowsVersion (every API reads the declared version, not the machine's), gtest StealthWindowsVersionGrammar (the grammar, nothing written for a malformed value, the state of each value, the refusal below build 10240, each question about the host and that it asks the kernel and not the declaration), node juggler/tests/windows_registry_answers_the_declared_version.test.mjs (the registry values answer the declaration), build/stealth_check_version_reads.py (every read of the version says whether it wants the declared one or the host's), wrapper:tests/test_a_windows_host_below_the_declared_builds_opens_a_page_e2e.py (suite wrapper.e2e.host_floor, on a windows-2022 runner)

## What it does

The version of Windows that a process reads is born declared, once, in the process environment block (PEB) of every process of the browser, and every reader derives from it. Windows only.

1. `wmain` (toolkit/xre/nsWindowsWMain.cpp, textually included by the bootstrap code of firefox.exe, the plugin/content process main and xpcshell) calls `StealthDeclareWindowsVersion` as its first statement. It reads STEALTHFOX_WINDOWS_VERSION with GetEnvironmentVariableW into a fixed buffer; when the value is exactly "10.0.<build>.<ubr>" (decimal digits only, no sign, space or trailing text, build 1..65535 because the PEB field is a USHORT, ubr 0..4294967295) it writes OSMajorVersion, OSMinorVersion and OSBuildNumber of this process's PEB. Absent, empty, too long or malformed: nothing is written and the process keeps the kernel's version. No log, no other read.
2. ntdll's RtlGetVersion reads those three fields; kernelbase's GetVersionExW and kernel32's VerifyVersionInfoW go through it, so do the version helpers of Firefox (mfbt WindowsVersion.h, NSPR, nsSystemInfo, GfxInfo), the libraries that ask Windows directly and the DLLs of Windows loaded in the process. The environment is inherited, and every child process passes through wmain, so every process declares the same version. KUSER_SHARED_DATA, the kernel's read-only page, keeps the host's version; only the gate reads it (step 4), to refuse, never to declare.
3. The update build number (UBR) is not in the PEB. The registry values that carry the version (HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion: CurrentBuild and CurrentBuildNumber as REG_SZ, UBR as REG_DWORD) are read by telemetry, the experiment targeting and the update URL through `WindowsRegistry.readRegKey`. Its head asks `stealthDeclaresWindowsVersionValue` first: true only for that key and those three names (case-insensitive), with the variable well formed by the same grammar and `Services.sysinfo` build equal to the declared build (the process runs the declared version: one truth with the PEB). Then `stealthWindowsVersionValue` answers from the declaration. Every other root, key or value goes to the registry.
4. With the engine on (zoom.stealth.fpp.hw_seed > 0) the declaration is required: at the end of `StealthAssertDeclarationsComplete` (platform/declaration-gate) `StealthWindowsVersionOfThisProcess` classifies it with `StealthWindowsVersionStateOf`, the same grammar function as step 1, then with `StealthWindowsVersionStateOnHost` against the build of the kernel. Missing (no variable, or an empty one) refuses like every missing declaration; Malformed refuses and the message says the value, or its length; NotRunning (well formed, but this process runs another version, so wmain did not write it) refuses and the message says both versions; HostTooOld (the kernel is below `kStealthLowestHostBuild` = 10240, the oldest Windows this browser runs on) refuses and the message says the builds. A binary with no seed never reaches the gate and keeps the kernel's version.
5. A host may be older than the declaration, so what picks a call into Windows asks the host and what a page reads follows the declaration. `StealthIsWin11OrLater` and the other `…OrLater` questions, `StealthHostBuildAtLeast` and `StealthHostKernelBuildFor` read the build of the kernel (KUSER_SHARED_DATA, which the PEB write does not change); `mfbt/WindowsVersion.h` includes the header, so a file that asks them includes nothing of ours. The copies of the version that the sandbox (Chromium's `OSInfo`) and libwebrtc keep get the host's build. `build/stealth_check_version_reads.py` is red on a read that nobody has assigned to one of the two.

## Our files

- `toolkit/xre/StealthWindowsVersion.h`: the parser, the declaration written into the PEB, the states of a declaration, the build of the kernel and the questions about the host. Windows only, all inline.
- `toolkit/modules/StealthWindowsVersion.sys.mjs`: `stealthDeclaresWindowsVersionValue(aRoot, aPath, aKey)`, `stealthWindowsVersionValue(aKey)`.
- `gfx/thebes/StealthDeclarationGate.cpp`: the refusal at the end of `StealthAssertDeclarationsComplete`.
- `build/stealth_check_version_reads.py`, `build/stealth_version_reads.json`: the check of every read of the version.
- `toolkit/xre/test/gtest/TestStealthWindowsVersion.cpp`, `TestStealthWindowsVersionGrammar.cpp`: the gtests.
- `juggler/tests/windows_registry_answers_the_declared_version.test.mjs`: the node test of the registry guard.

## Hooks in Mozilla files

- `toolkit/xre/nsWindowsWMain.cpp`:
  - registration: `#include "StealthWindowsVersion.h"` in a block of ours after `#include "StealthPipeStdio.h"`.
  - notice in wmain: `StealthDeclareWindowsVersion();` as the first statement, before `SanitizeEnvironmentVariables();`.
- `toolkit/modules/WindowsRegistry.sys.mjs`:
  - registration: the import of the two functions of `StealthWindowsVersion.sys.mjs`.
  - guard in readRegKey: `if (stealthDeclaresWindowsVersionValue(aRoot, aPath, aKey)) { return stealthWindowsVersionValue(aKey); }` as the first statement.
- `toolkit/modules/moz.build`: registration of `StealthWindowsVersion.sys.mjs` in `EXTRA_JS_MODULES`.
- `toolkit/xre/test/gtest/moz.build`: registration of the two gtests, in the WINNT block.

- `mfbt/WindowsVersion.h` includes our header, and `mfbt/moz.build` exports it.
- The questions about the host, one line each, in `accessible/windows/msaa/CompatibilityUIA.cpp`, `gfx/thebes/gfxPlatform.cpp` (two), `mozglue/misc/WindowsDpiInitialization.cpp`, `netwerk/dns/nsHostResolver.cpp`, `security/sandbox/win/src/sandboxbroker/sandboxBroker.cpp` (four), `toolkit/xre/dllservices/mozglue/WindowsMsctfInitialization.cpp`, `toolkit/xre/nsAppRunner.cpp`, `widget/windows/WinUtils.cpp`, `xpcom/base/nsSystemInfo.cpp`, and `gfx/thebes/gfxDWriteFontList.cpp` (`StealthWithFontFace5`, platform/fonts).
- `security/sandbox/chromium/base/win/windows_version.cc` and `third_party/libwebrtc/rtc_base/win/windows_version.cc`: the include and `dwBuildNumber = StealthHostKernelBuildFor(...)`.

## Not covered

- What runs before wmain (the CRT, mozglue's DllMain, the launcher blocklist, msctf) reads the host's version; none of it reaches a page.
- A capacity that only a build later than the host's has is not there: what a page reads is the declaration's, what Windows does is the host's.
- GfxInfo reads its own override, MOZ_GFX_SPOOF_WINDOWS_VERSION, which the core writes from the same tuple.
- libwebrtc and the Chromium base library read the registry themselves: no reader of a page is known.

## Shape

chosen: hooks=27 files=18 removed=14 conflicts=0; declared answer given by the version helper instead of the PEB: hooks=22 files=15 removed=15 conflicts=0; why a helper answers only the callers that include it, so one process would hold two Windows versions, the declared one and the host one.

The other shape drops the write in nsWindowsWMain.cpp and the two copies in the sandbox and WebRTC `windows_version.cc`, and wraps the VerifyVersionInfoW call of mfbt/WindowsVersion.h.
GetVersionEx in widget/windows/GfxInfo.cpp and nsprpub ntmisc.c, and the DLLs of Windows loaded in the process, never go through mfbt/WindowsVersion.h.
ntdll RtlGetVersion reads the PEB and all of them derive from it, so the value is written there, once.
