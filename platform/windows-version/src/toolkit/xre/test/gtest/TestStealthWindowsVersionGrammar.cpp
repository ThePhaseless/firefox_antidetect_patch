/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Windows only. What this suite proves: the declaration of the version of
// Windows (toolkit/xre/StealthWindowsVersion.h) has a strict grammar, exactly
// "10.0.<build>.<ubr>"; a value that is not that writes nothing into the
// process environment block; with no variable the process keeps the version
// the kernel gave it; with a well-formed value the APIs that read the block
// follow it; and StealthWindowsVersionStateOf, the classification the gate
// refuses a launch on, tells a missing, a malformed, a not applied and a
// declared version apart; StealthWindowsVersionStateOnHost refuses a host
// whose kernel is older than the lowest declared build. The suite runs with no
// STEALTHFOX_WINDOWS_VERSION in its environment (the one that has it is
// StealthWindowsVersion). Every test that writes the block restores the
// kernel's version before it ends.

#include "gtest/gtest.h"

#include "../../StealthWindowsVersion.h"

#include <stdint.h>
#include <string.h>
#include <windows.h>

#include <string>

#pragma warning(push)
#pragma warning(disable : 4996)  // GetVersionExW is deprecated

namespace {

struct StealthWinGramVersion {
  DWORD mMajor = 0;
  DWORD mMinor = 0;
  DWORD mBuild = 0;
};

// What the kernel keeps in KUSER_SHARED_DATA, a page it owns and maps
// read-only in every process.
StealthWinGramVersion StealthWinGramKernel() {
  const volatile unsigned char* page =
      reinterpret_cast<const volatile unsigned char*>(0x7FFE0000);
  StealthWinGramVersion kernel;
  kernel.mBuild =
      *reinterpret_cast<const volatile uint32_t*>(page + 0x260) & 0xFFFF;
  kernel.mMajor = *reinterpret_cast<const volatile uint32_t*>(page + 0x26C);
  kernel.mMinor = *reinterpret_cast<const volatile uint32_t*>(page + 0x270);
  return kernel;
}

// What RtlGetVersion reads from the process environment block.
StealthWinGramVersion StealthWinGramRtl() {
  using RtlGetVersionFn = LONG(WINAPI*)(RTL_OSVERSIONINFOEXW*);
  StealthWinGramVersion version;
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  auto rtlGetVersion = ntdll ? reinterpret_cast<RtlGetVersionFn>(
                                   GetProcAddress(ntdll, "RtlGetVersion"))
                             : nullptr;
  RTL_OSVERSIONINFOEXW info;
  memset(&info, 0, sizeof(info));
  info.dwOSVersionInfoSize = sizeof(info);
  if (rtlGetVersion && rtlGetVersion(&info) == 0) {
    version.mMajor = info.dwMajorVersion;
    version.mMinor = info.dwMinorVersion;
    version.mBuild = info.dwBuildNumber;
  }
  return version;
}

bool StealthWinGramAtLeast(DWORD aBuild) {
  OSVERSIONINFOEXW info;
  memset(&info, 0, sizeof(info));
  info.dwOSVersionInfoSize = sizeof(info);
  info.dwMajorVersion = 10;
  info.dwMinorVersion = 0;
  info.dwBuildNumber = aBuild;
  DWORDLONG mask = 0;
  mask = VerSetConditionMask(mask, VER_MAJORVERSION, VER_GREATER_EQUAL);
  mask = VerSetConditionMask(mask, VER_MINORVERSION, VER_GREATER_EQUAL);
  mask = VerSetConditionMask(mask, VER_BUILDNUMBER, VER_GREATER_EQUAL);
  return VerifyVersionInfoW(
             &info, VER_MAJORVERSION | VER_MINORVERSION | VER_BUILDNUMBER,
             mask) != FALSE;
}

// Puts the kernel's version back into the block when the test ends, whatever
// the test did, and removes the variable for the time of the test.
class StealthWinGramRestore {
 public:
  StealthWinGramRestore() {
    DWORD length = GetEnvironmentVariableW(L"STEALTHFOX_WINDOWS_VERSION",
                                           mSaved, ARRAYSIZE(mSaved));
    mHadVariable = length > 0 && length < ARRAYSIZE(mSaved);
    SetEnvironmentVariableW(L"STEALTHFOX_WINDOWS_VERSION", nullptr);
  }
  ~StealthWinGramRestore() {
    std::wstring kernel =
        L"10.0." + std::to_wstring(StealthWinGramKernel().mBuild) + L".0";
    StealthDeclareWindowsVersionFrom(kernel.c_str());
    if (mHadVariable) {
      SetEnvironmentVariableW(L"STEALTHFOX_WINDOWS_VERSION", mSaved);
    }
  }

 private:
  wchar_t mSaved[64] = {};
  bool mHadVariable = false;
};

}  // namespace

TEST(StealthWindowsVersionGrammar, WithNoVariableTheProcessKeepsTheKernelsVersion) {
  StealthWinGramRestore restore;
  StealthWinGramVersion kernel = StealthWinGramKernel();
  StealthWinGramVersion before = StealthWinGramRtl();
  EXPECT_EQ(before.mMajor, kernel.mMajor);
  EXPECT_EQ(before.mMinor, kernel.mMinor);
  EXPECT_EQ(before.mBuild, kernel.mBuild);

  StealthDeclareWindowsVersion();

  StealthWinGramVersion after = StealthWinGramRtl();
  EXPECT_EQ(after.mMajor, before.mMajor);
  EXPECT_EQ(after.mMinor, before.mMinor);
  EXPECT_EQ(after.mBuild, before.mBuild);
}

TEST(StealthWindowsVersionGrammar, AMalformedValueWritesNothing) {
  StealthWinGramRestore restore;
  const wchar_t* const malformed[] = {
      L"",
      L"10.0",
      L"10.0.26200",
      L"10.0.26200.",
      L"10.0..1",
      L"10.0.26200.9711x",
      L"10.0.26200.9711.1",
      L" 10.0.26200.1",
      L"10.0.26200.1 ",
      L"10.0.26200.1\n",
      L"+10.0.26200.1",
      L"11.0.26200.1",
      L"10.1.26200.1",
      L"10.0.0.1",
      L"10.0.65536.1",
      L"10.0.26200.4294967296",
      L"10.0.-1.1",
      L"10.0.26200.-1",
      L"10.0.2620O.1",
  };
  StealthWinGramVersion before = StealthWinGramRtl();
  for (const wchar_t* value : malformed) {
    uint32_t build = 0;
    uint32_t ubr = 0;
    EXPECT_FALSE(StealthParseWindowsVersion(value, &build, &ubr)) << value;
    EXPECT_FALSE(StealthDeclareWindowsVersionFrom(value)) << value;
    StealthWinGramVersion after = StealthWinGramRtl();
    EXPECT_EQ(after.mMajor, before.mMajor) << value;
    EXPECT_EQ(after.mMinor, before.mMinor) << value;
    EXPECT_EQ(after.mBuild, before.mBuild) << value;
  }
  EXPECT_FALSE(StealthDeclareWindowsVersionFrom(nullptr));
  StealthWinGramVersion after = StealthWinGramRtl();
  EXPECT_EQ(after.mBuild, before.mBuild);
}

TEST(StealthWindowsVersionGrammar, TheLimitsOfTheGrammarAreTheLimitsOfTheFields) {
  uint32_t build = 0;
  uint32_t ubr = 0;
  ASSERT_TRUE(StealthParseWindowsVersion(L"10.0.1.0", &build, &ubr));
  EXPECT_EQ(build, 1u);
  EXPECT_EQ(ubr, 0u);
  ASSERT_TRUE(
      StealthParseWindowsVersion(L"10.0.65535.4294967295", &build, &ubr));
  EXPECT_EQ(build, 65535u);
  EXPECT_EQ(ubr, 4294967295u);
  ASSERT_TRUE(StealthParseWindowsVersion(L"10.0.26200.9711", &build, &ubr));
  EXPECT_EQ(build, 26200u);
  EXPECT_EQ(ubr, 9711u);
}

TEST(StealthWindowsVersionGrammar, AMissingValueIsMissing) {
  uint32_t declared = 0;
  EXPECT_EQ(StealthWindowsVersionStateOf(nullptr, 10, 0, 26200, &declared),
            StealthWindowsVersionState::Missing);
  EXPECT_EQ(StealthWindowsVersionStateOf(L"", 10, 0, 26200, &declared),
            StealthWindowsVersionState::Missing);
  // Not missing: a value that is there, even if it is not well formed.
  EXPECT_NE(StealthWindowsVersionStateOf(L" ", 10, 0, 26200, &declared),
            StealthWindowsVersionState::Missing);
  EXPECT_NE(StealthWindowsVersionStateOf(L"10.0.26200.9711", 10, 0, 26200,
                                         &declared),
            StealthWindowsVersionState::Missing);
}

TEST(StealthWindowsVersionGrammar, AMalformedValueIsMalformed) {
  const wchar_t* const malformed[] = {
      L"10.0",
      L"10.0.26200",
      L"10.0.26200.",
      L"10.0..1",
      L"10.0.26200.9711x",
      L"10.0.26200.9711.1",
      L" 10.0.26200.1",
      L"10.0.26200.1 ",
      L"10.0.26200.1\n",
      L"+10.0.26200.1",
      L"11.0.26200.1",
      L"10.1.26200.1",
      L"10.0.0.1",
      L"10.0.65536.1",
      L"10.0.26200.4294967296",
      L"10.0.-1.1",
      L"10.0.26200.-1",
      L"10.0.2620O.1",
  };
  for (const wchar_t* value : malformed) {
    // Whatever the process runs: the grammar is judged before the process.
    uint32_t declared = 0;
    EXPECT_EQ(StealthWindowsVersionStateOf(value, 10, 0, 26200, &declared),
              StealthWindowsVersionState::Malformed)
        << value;
    EXPECT_EQ(StealthWindowsVersionStateOf(value, 6, 2, 9200, &declared),
              StealthWindowsVersionState::Malformed)
        << value;
  }
}

TEST(StealthWindowsVersionGrammar, AVersionTheProcessDoesNotRunIsNotRunning) {
  const wchar_t* const value = L"10.0.26200.9711";
  uint32_t declared = 0;
  EXPECT_EQ(StealthWindowsVersionStateOf(value, 10, 0, 20348, &declared),
            StealthWindowsVersionState::NotRunning);
  EXPECT_EQ(StealthWindowsVersionStateOf(value, 10, 0, 26201, &declared),
            StealthWindowsVersionState::NotRunning);
  EXPECT_EQ(StealthWindowsVersionStateOf(value, 6, 2, 26200, &declared),
            StealthWindowsVersionState::NotRunning);
  EXPECT_EQ(StealthWindowsVersionStateOf(value, 10, 1, 26200, &declared),
            StealthWindowsVersionState::NotRunning);
  // Nothing is declared by a version that is not running.
  EXPECT_EQ(declared, 0u);
}

TEST(StealthWindowsVersionGrammar, AVersionTheProcessRunsIsDeclared) {
  uint32_t declared = 0;
  EXPECT_EQ(StealthWindowsVersionStateOf(L"10.0.26200.9711", 10, 0, 26200,
                                         &declared),
            StealthWindowsVersionState::Declared);
  EXPECT_EQ(declared, 26200u);
  EXPECT_EQ(StealthWindowsVersionStateOf(L"10.0.1.0", 10, 0, 1, &declared),
            StealthWindowsVersionState::Declared);
  EXPECT_EQ(declared, 1u);
  EXPECT_EQ(StealthWindowsVersionStateOf(L"10.0.65535.4294967295", 10, 0,
                                         65535, &declared),
            StealthWindowsVersionState::Declared);
  EXPECT_EQ(declared, 65535u);
}

TEST(StealthWindowsVersionGrammar, AHostBelowWindows10IsRefused) {
  using State = StealthWindowsVersionState;
  for (uint32_t host : {9600u, kStealthLowestHostBuild - 1}) {
    EXPECT_EQ(StealthWindowsVersionStateOnHost(State::Declared, host),
              State::HostTooOld)
        << host;
  }
  // Windows 10 1507, Server 2016, Server 2019, Server 2022, Windows 10 22H2
  // and the Windows 11 builds all run the browser.
  for (uint32_t host :
       {10240u, 14393u, 17763u, 20348u, 19045u, 22631u, 26300u}) {
    EXPECT_EQ(StealthWindowsVersionStateOnHost(State::Declared, host),
              State::Declared)
        << host;
  }
  // The source of the floor is the oldest Windows this Firefox runs on:
  // Windows 10 1507, build 10240.
  EXPECT_EQ(kStealthLowestHostBuild, 10240u);
}

TEST(StealthWindowsVersionGrammar, AChoiceOfACallAsksTheHostNotTheDeclaration) {
  StealthWinGramRestore restore;
  const uint32_t host = StealthHostKernelBuild();
  ASSERT_TRUE(StealthDeclareWindowsVersionFrom(L"10.0.65535.1"));
  EXPECT_TRUE(StealthHostBuildAtLeast(host));
  EXPECT_FALSE(StealthHostBuildAtLeast(host + 1));
  EXPECT_EQ(StealthHostKernelBuildFor(65535), host);
  // What a page reads stays the declaration.
  EXPECT_EQ(StealthWinGramRtl().mBuild, 65535u);
}

// One row for each question a caller in Gecko or the sandbox asks: the host
// one build below answers no, the host at the build answers yes, whatever the
// process declares.
TEST(StealthWindowsVersionGrammar, EachQuestionAboutTheHostHasItsOwnBuild) {
  struct Question {
    bool (*mAsk)(uint32_t);
    uint32_t mBuild;
  };
  const Question questions[] = {
      {StealthIsWin10AnniversaryUpdateOrLater, 14393},
      {StealthIsWin10CreatorsUpdateOrLater, 15063},
      {StealthIsWin10FallCreatorsUpdateOrLater, 16299},
      {StealthIsWin10Sep2018UpdateOrLater, 17763},
      {StealthIsWin11OrLater, 22000},
      {StealthIsWin1122H2OrLater, 22621},
  };
  for (const Question& question : questions) {
    EXPECT_FALSE(question.mAsk(question.mBuild - 1)) << question.mBuild;
    EXPECT_TRUE(question.mAsk(question.mBuild)) << question.mBuild;
  }
}

TEST(StealthWindowsVersionGrammar, TheOtherStatesKeepTheirRefusalOnAnyHost) {
  using State = StealthWindowsVersionState;
  for (uint32_t host : {20348u, 26300u}) {
    EXPECT_EQ(StealthWindowsVersionStateOnHost(State::Missing, host),
              State::Missing)
        << host;
    EXPECT_EQ(StealthWindowsVersionStateOnHost(State::Malformed, host),
              State::Malformed)
        << host;
    EXPECT_EQ(StealthWindowsVersionStateOnHost(State::NotRunning, host),
              State::NotRunning)
        << host;
  }
}

TEST(StealthWindowsVersionGrammar, TheHostBuildIsTheKernelsNotTheDeclaration) {
  StealthWinGramRestore restore;
  ASSERT_TRUE(StealthDeclareWindowsVersionFrom(L"10.0.20348.1"));
  // The process follows the declaration; the kernel's page does not.
  EXPECT_EQ(StealthWinGramRtl().mBuild, 20348u);
  EXPECT_EQ(StealthHostKernelBuild(), StealthWinGramKernel().mBuild);
  // Negative control: unless the host itself is build 20348, the host build
  // differs from what the process now reads (the gtest runner is a 26100
  // host).
  if (StealthWinGramKernel().mBuild != 20348) {
    EXPECT_NE(StealthHostKernelBuild(), StealthWinGramRtl().mBuild);
  }
}

TEST(StealthWindowsVersionGrammar, AWellFormedValueMakesTheApisFollowIt) {
  StealthWinGramRestore restore;
  StealthWinGramVersion kernel = StealthWinGramKernel();
  // One build above the machine's: it differs from the kernel's, and it stays
  // clear of the builds the code of Firefox compares with.
  DWORD declared = kernel.mBuild + 1;
  std::wstring value = L"10.0." + std::to_wstring(declared) + L".123";

  ASSERT_TRUE(StealthDeclareWindowsVersionFrom(value.c_str()));

  StealthWinGramVersion rtl = StealthWinGramRtl();
  EXPECT_EQ(rtl.mMajor, 10u);
  EXPECT_EQ(rtl.mMinor, 0u);
  EXPECT_EQ(rtl.mBuild, declared);

  OSVERSIONINFOEXW info;
  memset(&info, 0, sizeof(info));
  info.dwOSVersionInfoSize = sizeof(info);
  ASSERT_TRUE(GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&info)));
  EXPECT_EQ(info.dwMajorVersion, 10u);
  EXPECT_EQ(info.dwMinorVersion, 0u);
  EXPECT_EQ(info.dwBuildNumber, declared);

  EXPECT_TRUE(StealthWinGramAtLeast(declared));
  EXPECT_FALSE(StealthWinGramAtLeast(declared + 1));

  // The kernel's page is not the process's: it still says the machine's.
  EXPECT_EQ(StealthWinGramKernel().mBuild, kernel.mBuild);
}

TEST(StealthWindowsVersionGrammar, TheKernelsVersionComesBackAfterADeclaration) {
  StealthWinGramVersion kernel = StealthWinGramKernel();
  {
    StealthWinGramRestore restore;
    std::wstring value =
        L"10.0." + std::to_wstring(kernel.mBuild + 1) + L".1";
    ASSERT_TRUE(StealthDeclareWindowsVersionFrom(value.c_str()));
    EXPECT_EQ(StealthWinGramRtl().mBuild, kernel.mBuild + 1);
  }
  StealthWinGramVersion after = StealthWinGramRtl();
  EXPECT_EQ(after.mMajor, kernel.mMajor);
  EXPECT_EQ(after.mMinor, kernel.mMinor);
  EXPECT_EQ(after.mBuild, kernel.mBuild);
}

#pragma warning(pop)
