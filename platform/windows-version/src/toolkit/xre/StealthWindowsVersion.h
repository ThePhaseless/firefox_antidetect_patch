/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef toolkit_xre_StealthWindowsVersion_h
#define toolkit_xre_StealthWindowsVersion_h

// Windows only. Textually included into the wmain bootstrap code through
// nsWindowsWMain.cpp (browser/app/nsBrowserApp.cpp,
// ipc/app/MozillaRuntimeMain.cpp, js/xpconnect/shell/xpcshell.cpp), so
// everything here is inline.

#ifndef XP_WIN
#  error This file only makes sense on Windows.
#endif

#include <stdint.h>
#include <windows.h>

// Where the version of Windows is born, for every process of the browser.
//
// The launcher of the browser declares the version of the Windows it presents
// in the environment variable STEALTHFOX_WINDOWS_VERSION, spelled
// "10.0.<build>.<ubr>". wmain runs this first, in the launcher process and in
// every child (the environment is inherited), and writes the three fields that
// Windows itself keeps in the process environment block (PEB): OSMajorVersion,
// OSMinorVersion and OSBuildNumber. ntdll's RtlGetVersion reads exactly these
// fields, kernelbase's GetVersionExW and kernel32's VerifyVersionInfoW go
// through it, and so does every reader of the process (the version helpers of
// Firefox, NSPR, the graphics information, the libraries that ask Windows
// directly, the DLLs of Windows loaded in the process): they all derive from
// this one place, so there is no second value to disagree with it. This is
// also where Windows puts the version of a compatibility mode.
//
// The update build number (UBR) is not in the PEB. It is only parsed here, as
// part of the one declaration; the registry values that carry it
// (CurrentBuild, CurrentBuildNumber, UBR) are answered from the same variable
// by toolkit/modules/StealthWindowsVersion.sys.mjs.
//
// With no variable, or one that is not exactly "10.0.<build>.<ubr>", nothing
// is written: the process keeps the version the kernel gave it.

inline bool StealthParseWindowsVersion(const wchar_t* aValue, uint32_t* aBuild,
                                       uint32_t* aUbr) {
  const wchar_t* p = aValue;
  const wchar_t kPrefix[] = L"10.0.";
  for (const wchar_t* c = kPrefix; *c; ++c, ++p) {
    if (*p != *c) {
      return false;
    }
  }
  // Decimal digits only: no sign, no space, no trailing text.
  uint64_t build = 0;
  const wchar_t* digits = p;
  for (; *p >= L'0' && *p <= L'9'; ++p) {
    build = build * 10 + (*p - L'0');
    if (build > 65535) {  // the PEB field is a USHORT
      return false;
    }
  }
  if (p == digits || *p != L'.' || build < 1) {
    return false;
  }
  ++p;
  uint64_t ubr = 0;
  digits = p;
  for (; *p >= L'0' && *p <= L'9'; ++p) {
    ubr = ubr * 10 + (*p - L'0');
    if (ubr > 4294967295ULL) {
      return false;
    }
  }
  if (p == digits || *p != L'\0') {
    return false;
  }
  *aBuild = static_cast<uint32_t>(build);
  *aUbr = static_cast<uint32_t>(ubr);
  return true;
}

// Writes the version of aValue ("10.0.<build>.<ubr>") into the PEB of this
// process and returns true; when aValue is not exactly that, writes nothing and
// returns false.
inline bool StealthDeclareWindowsVersionFrom(const wchar_t* aValue) {
  uint32_t build = 0;
  uint32_t ubr = 0;
  if (!aValue || !StealthParseWindowsVersion(aValue, &build, &ubr)) {
    return false;
  }
  // The PEB pointer is in the TEB (0x60 on 64-bit, 0x30 on 32-bit); the three
  // fields of the PEB are at 0x118, 0x11C and 0x120 on 64-bit and at 0xA4,
  // 0xA8 and 0xAC on 32-bit (OSBuildNumber is a USHORT). The TEB type is not
  // needed, so winternl.h stays out.
  constexpr bool k64 = sizeof(void*) == 8;
  unsigned char* teb = reinterpret_cast<unsigned char*>(NtCurrentTeb());
  unsigned char* peb = *reinterpret_cast<unsigned char**>(teb + (k64 ? 0x60 : 0x30));
  if (!peb) {
    return false;
  }
  *reinterpret_cast<ULONG*>(peb + (k64 ? 0x118 : 0xA4)) = 10;
  *reinterpret_cast<ULONG*>(peb + (k64 ? 0x11C : 0xA8)) = 0;
  *reinterpret_cast<USHORT*>(peb + (k64 ? 0x120 : 0xAC)) =
      static_cast<USHORT>(build);
  return true;
}

inline void StealthDeclareWindowsVersion() {
  wchar_t value[64];
  DWORD length = GetEnvironmentVariableW(L"STEALTHFOX_WINDOWS_VERSION", value,
                                         ARRAYSIZE(value));
  if (length == 0 || length >= ARRAYSIZE(value)) {
    return;
  }
  StealthDeclareWindowsVersionFrom(value);
}

// The lowest build of Windows a host can have: 10240, Windows 10 1507, the
// oldest Windows this Firefox runs on. A host from there on runs a declared
// version because every choice of a call into Windows asks the host's kernel
// (StealthHostBuildAtLeast), while what a page reads stays the declaration
// (mfbt/WindowsVersion.h). Below it the launch is refused.
constexpr uint32_t kStealthLowestHostBuild = 10240;

// The build of the kernel of this host, from KUSER_SHARED_DATA: the page the
// kernel owns and maps read-only in every process, at 0x7FFE0000 (NtBuildNumber
// is at offset 0x260). The write into the PEB does not change it (measured:
// after a write of build 20348 into the PEB of a process on a 26300 host,
// KUSER_SHARED_DATA still reads 26300, while RtlGetVersion,
// RtlGetNtVersionNumbers, VerifyVersionInfoW and RtlGetDeviceFamilyInfoEnum
// follow the PEB).
inline uint32_t StealthHostKernelBuild() {
  const volatile unsigned char* page =
      reinterpret_cast<const volatile unsigned char*>(0x7FFE0000);
  return *reinterpret_cast<const volatile uint32_t*>(page + 0x260) & 0xFFFF;
}

// Whether the kernel of this host is at least aBuild: the one question of code
// that picks a call into Windows. On a host older than the declaration, a
// choice made from the declared version reaches code that is not there (on
// build 20348, MicaAvailable() loading the Windows App SDK ends the process
// with 0xE0464645).
inline bool StealthHostBuildAtLeast(uint32_t aBuild) {
  return StealthHostKernelBuild() >= aBuild;
}

// The build a library that keeps its own copy of the version has to hold
// (Chromium's OSInfo in the sandbox, and libwebrtc's own copy, which picks its
// capture and audio interfaces): the host's, whatever it read.
inline uint32_t StealthHostKernelBuildFor(uint32_t /* aReadBuild */) {
  return StealthHostKernelBuild();
}

// The questions of mfbt/WindowsVersion.h under the same names, about what this
// host can do: every caller leaves the argument out. The gtests pass a build of
// their own.
inline bool StealthIsWin10AnniversaryUpdateOrLater(
    uint32_t aHostBuild = StealthHostKernelBuild()) {
  return aHostBuild >= 14393;
}
inline bool StealthIsWin10CreatorsUpdateOrLater(
    uint32_t aHostBuild = StealthHostKernelBuild()) {
  return aHostBuild >= 15063;
}
inline bool StealthIsWin10FallCreatorsUpdateOrLater(
    uint32_t aHostBuild = StealthHostKernelBuild()) {
  return aHostBuild >= 16299;
}
inline bool StealthIsWin10Sep2018UpdateOrLater(
    uint32_t aHostBuild = StealthHostKernelBuild()) {
  return aHostBuild >= 17763;
}
inline bool StealthIsWin11OrLater(
    uint32_t aHostBuild = StealthHostKernelBuild()) {
  return aHostBuild >= 22000;
}
inline bool StealthIsWin1122H2OrLater(
    uint32_t aHostBuild = StealthHostKernelBuild()) {
  return aHostBuild >= 22621;
}

// What the declaration of the version of Windows is, seen by the gate that
// refuses a launch with the engine on (gfx/thebes/StealthDeclarationGate.cpp):
//   Declared   - well formed, and this process runs exactly that version;
//   Missing    - no variable, or an empty one;
//   Malformed  - not exactly "10.0.<build>.<ubr>" (grammar above);
//   NotRunning - well formed, but this process runs another version, so the
//                write at the start of wmain did not happen in it;
//   HostTooOld - well formed and applied, but the kernel of the host is older
//                than kStealthLowestHostBuild.
enum class StealthWindowsVersionState {
  Declared,
  Missing,
  Malformed,
  NotRunning,
  HostTooOld
};

// The pure part: classifies aValue against the version the process runs
// (aMajor, aMinor, aBuild). The grammar is StealthParseWindowsVersion, the one
// copy. On Declared, writes the declared build into *aDeclaredBuild.
inline StealthWindowsVersionState StealthWindowsVersionStateOf(
    const wchar_t* aValue, uint32_t aMajor, uint32_t aMinor, uint32_t aBuild,
    uint32_t* aDeclaredBuild) {
  if (!aValue || !*aValue) {
    return StealthWindowsVersionState::Missing;
  }
  uint32_t build = 0;
  uint32_t ubr = 0;
  if (!StealthParseWindowsVersion(aValue, &build, &ubr)) {
    return StealthWindowsVersionState::Malformed;
  }
  if (aMajor != 10 || aMinor != 0 || aBuild != build) {
    return StealthWindowsVersionState::NotRunning;
  }
  *aDeclaredBuild = build;
  return StealthWindowsVersionState::Declared;
}

// The pure part that looks at the host: a declaration that is applied
// (Declared) on a host whose kernel is older than kStealthLowestHostBuild is
// HostTooOld; every other state keeps its own refusal.
inline StealthWindowsVersionState StealthWindowsVersionStateOnHost(
    StealthWindowsVersionState aState, uint32_t aHostBuild) {
  if (aState == StealthWindowsVersionState::Declared &&
      aHostBuild < kStealthLowestHostBuild) {
    return StealthWindowsVersionState::HostTooOld;
  }
  return aState;
}

// What StealthWindowsVersionOfThisProcess read, with what the message of a
// refusal says.
struct StealthWindowsVersionReading {
  StealthWindowsVersionState mState = StealthWindowsVersionState::Missing;
  // The variable, when it fits and is not empty.
  wchar_t mValue[64] = {};
  // Its length, for the message about a value of 64 characters or more.
  DWORD mLength = 0;
  // Set on Declared and on NotRunning.
  uint32_t mDeclaredBuild = 0;
  // The version this process runs, from RtlGetVersion.
  uint32_t mMajor = 0;
  uint32_t mMinor = 0;
  uint32_t mBuild = 0;
  // The build of the kernel of the host (StealthHostKernelBuild), set on every
  // reading.
  uint32_t mHostBuild = 0;
};

// Reads STEALTHFOX_WINDOWS_VERSION the way StealthDeclareWindowsVersion does (a
// buffer of 64: 0 is Missing, 64 or more is Malformed) and the version of this
// process the way every reader of it does (RtlGetVersion), then classifies.
inline StealthWindowsVersionReading StealthWindowsVersionOfThisProcess() {
  StealthWindowsVersionReading reading;
  reading.mHostBuild = StealthHostKernelBuild();
  reading.mLength = GetEnvironmentVariableW(L"STEALTHFOX_WINDOWS_VERSION",
                                            reading.mValue,
                                            ARRAYSIZE(reading.mValue));
  if (reading.mLength == 0) {
    reading.mValue[0] = L'\0';
    reading.mState = StealthWindowsVersionState::Missing;
    return reading;
  }
  if (reading.mLength >= ARRAYSIZE(reading.mValue)) {
    reading.mValue[0] = L'\0';
    reading.mState = StealthWindowsVersionState::Malformed;
    return reading;
  }
  using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  auto rtlGetVersion = ntdll ? reinterpret_cast<RtlGetVersionFn>(
                                   GetProcAddress(ntdll, "RtlGetVersion"))
                             : nullptr;
  OSVERSIONINFOW info = {};
  info.dwOSVersionInfoSize = sizeof(info);
  if (rtlGetVersion && rtlGetVersion(&info) == 0) {
    reading.mMajor = info.dwMajorVersion;
    reading.mMinor = info.dwMinorVersion;
    reading.mBuild = info.dwBuildNumber;
  }
  reading.mState = StealthWindowsVersionStateOnHost(
      StealthWindowsVersionStateOf(reading.mValue, reading.mMajor,
                                   reading.mMinor, reading.mBuild,
                                   &reading.mDeclaredBuild),
      reading.mHostBuild);
  if (reading.mState == StealthWindowsVersionState::NotRunning) {
    // For the message of the refusal: the build the variable declares.
    uint32_t ubr = 0;
    StealthParseWindowsVersion(reading.mValue, &reading.mDeclaredBuild, &ubr);
  }
  return reading;
}

#endif  // toolkit_xre_StealthWindowsVersion_h
