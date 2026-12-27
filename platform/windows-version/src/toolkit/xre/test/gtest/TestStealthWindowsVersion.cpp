/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Windows only. What this suite proves: the version of Windows that every
// reader in this process gets is the version the launcher declared in
// STEALTHFOX_WINDOWS_VERSION ("10.0.<build>.<ubr>"), not the version of the
// machine the process runs on. It reads the declaration from its own
// environment, then asks each API a page-facing reader goes through
// (RtlGetVersion, GetVersionExW, VerifyVersionInfoW, NSPR's PR_GetSystemInfo)
// and compares the answer with the declaration. KUSER_SHARED_DATA is the
// kernel's read-only page: it keeps the real version of the host, so the suite
// also proves that the declared build is not the host's (otherwise it could not
// tell a declaration from the machine).
//
// The gtest leg gives the suite its variable (scripts/ci/gtest_run.py): the
// value is the one the core gives to seed 3
// (invisible_core windows_version_to_declare(3) = "10.0.26200.9711"). Without
// the variable the suite is red, never skipped.

#include "gtest/gtest.h"

#include "../../StealthWindowsVersion.h"
#include "prsystem.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include <string>

#pragma warning(push)
#pragma warning(disable : 4996)  // GetVersionExW is deprecated

namespace {

struct StealthWinVerDeclared {
  uint32_t mBuild = 0;
  uint32_t mUbr = 0;
};

// "10.0.<build>.<ubr>", read minimally: the grammar itself is proven by
// StealthWindowsVersionGrammar.
bool StealthWinVerParse(const wchar_t* aText, StealthWinVerDeclared* aOut) {
  if (wcsncmp(aText, L"10.0.", 5) != 0) {
    return false;
  }
  wchar_t* end = nullptr;
  unsigned long build = wcstoul(aText + 5, &end, 10);
  if (!end || *end != L'.') {
    return false;
  }
  unsigned long ubr = wcstoul(end + 1, &end, 10);
  if (!end || *end != L'\0') {
    return false;
  }
  aOut->mBuild = build;
  aOut->mUbr = ubr;
  return true;
}

::testing::AssertionResult StealthWinVerRead(StealthWinVerDeclared* aOut) {
  wchar_t value[64];
  DWORD length = GetEnvironmentVariableW(L"STEALTHFOX_WINDOWS_VERSION", value,
                                         ARRAYSIZE(value));
  if (length == 0 || length >= ARRAYSIZE(value)) {
    return ::testing::AssertionFailure()
           << "STEALTHFOX_WINDOWS_VERSION is not set in this process: the "
              "gtest leg sets it for this suite (scripts/ci/gtest_run.py)";
  }
  if (!StealthWinVerParse(value, aOut) || aOut->mBuild == 0 ||
      aOut->mBuild > 0xFFFF) {
    return ::testing::AssertionFailure()
           << "STEALTHFOX_WINDOWS_VERSION is not 10.0.<build>.<ubr>";
  }
  return ::testing::AssertionSuccess();
}

// KUSER_SHARED_DATA: the page the kernel maps read-only at the same address in
// every process.
struct StealthWinVerKernel {
  uint32_t mBuild;
  uint32_t mMajor;
  uint32_t mMinor;
};

StealthWinVerKernel StealthWinVerKernelPage() {
  const volatile unsigned char* page =
      reinterpret_cast<const volatile unsigned char*>(0x7FFE0000);
  StealthWinVerKernel kernel;
  kernel.mBuild = *reinterpret_cast<const volatile uint32_t*>(page + 0x260) &
                  0xFFFF;
  kernel.mMajor = *reinterpret_cast<const volatile uint32_t*>(page + 0x26C);
  kernel.mMinor = *reinterpret_cast<const volatile uint32_t*>(page + 0x270);
  return kernel;
}

bool StealthWinVerRtl(RTL_OSVERSIONINFOEXW* aInfo) {
  using RtlGetVersionFn = LONG(WINAPI*)(RTL_OSVERSIONINFOEXW*);
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (!ntdll) {
    return false;
  }
  auto rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(
      GetProcAddress(ntdll, "RtlGetVersion"));
  if (!rtlGetVersion) {
    return false;
  }
  memset(aInfo, 0, sizeof(*aInfo));
  aInfo->dwOSVersionInfoSize = sizeof(*aInfo);
  return rtlGetVersion(aInfo) == 0;
}

// VerifyVersionInfoW(major 10, minor 0, build aBuild, all GREATER_EQUAL), as
// mfbt's IsWindows10BuildOrLater asks, without its cache.
bool StealthWinVerAtLeast(DWORD aBuild) {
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

}  // namespace

TEST(StealthWindowsVersion, TheGateReadsTheDeclaredVersionAsDeclared) {
  StealthWinVerDeclared declared;
  ASSERT_TRUE(StealthWinVerRead(&declared));
  RTL_OSVERSIONINFOEXW info;
  ASSERT_TRUE(StealthWinVerRtl(&info));

  StealthWindowsVersionReading reading = StealthWindowsVersionOfThisProcess();

  EXPECT_EQ(reading.mState, StealthWindowsVersionState::Declared);
  EXPECT_EQ(reading.mDeclaredBuild, 26200u);
  EXPECT_EQ(reading.mDeclaredBuild, declared.mBuild);
  EXPECT_EQ(reading.mMajor, 10u);
  EXPECT_EQ(reading.mMinor, 0u);
  EXPECT_EQ(reading.mBuild, info.dwBuildNumber);
}

TEST(StealthWindowsVersion, TheDeclaredBuildIsNotTheBuildOfTheMachine) {
  StealthWinVerDeclared declared;
  ASSERT_TRUE(StealthWinVerRead(&declared));
  StealthWinVerKernel kernel = StealthWinVerKernelPage();
  EXPECT_NE(kernel.mBuild, declared.mBuild)
      << "this machine runs the declared build " << declared.mBuild
      << ": the suite cannot tell the declaration from the machine; choose "
         "another seed (another declared build) for the gtest leg";
  EXPECT_EQ(kernel.mMajor, 10u);
  EXPECT_EQ(kernel.mMinor, 0u);
}

TEST(StealthWindowsVersion, RtlGetVersionGivesTheDeclaredVersion) {
  StealthWinVerDeclared declared;
  ASSERT_TRUE(StealthWinVerRead(&declared));
  RTL_OSVERSIONINFOEXW info;
  ASSERT_TRUE(StealthWinVerRtl(&info));
  EXPECT_EQ(info.dwMajorVersion, 10u);
  EXPECT_EQ(info.dwMinorVersion, 0u);
  EXPECT_EQ(info.dwBuildNumber, declared.mBuild);
}

TEST(StealthWindowsVersion, GetVersionExWGivesTheDeclaredVersion) {
  StealthWinVerDeclared declared;
  ASSERT_TRUE(StealthWinVerRead(&declared));
  OSVERSIONINFOEXW info;
  memset(&info, 0, sizeof(info));
  info.dwOSVersionInfoSize = sizeof(info);
  ASSERT_TRUE(GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&info)));
  EXPECT_EQ(info.dwMajorVersion, 10u);
  EXPECT_EQ(info.dwMinorVersion, 0u);
  EXPECT_EQ(info.dwBuildNumber, declared.mBuild);
}

TEST(StealthWindowsVersion, VerifyVersionInfoWFollowsTheDeclaredBuild) {
  StealthWinVerDeclared declared;
  ASSERT_TRUE(StealthWinVerRead(&declared));
  EXPECT_TRUE(StealthWinVerAtLeast(declared.mBuild));
  EXPECT_FALSE(StealthWinVerAtLeast(declared.mBuild + 1));
}

TEST(StealthWindowsVersion, NsprGivesTheDeclaredVersion) {
  StealthWinVerDeclared declared;
  ASSERT_TRUE(StealthWinVerRead(&declared));
  char release[32] = {};
  char build[32] = {};
  ASSERT_EQ(PR_GetSystemInfo(PR_SI_RELEASE, release, sizeof(release)),
            PR_SUCCESS);
  ASSERT_EQ(PR_GetSystemInfo(PR_SI_RELEASE_BUILD, build, sizeof(build)),
            PR_SUCCESS);
  EXPECT_STREQ(release, "10.0");
  EXPECT_EQ(std::string(build), std::to_string(declared.mBuild));
}

#pragma warning(pop)
