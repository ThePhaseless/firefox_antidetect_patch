/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// A file: URL whose path is a drive letter alone is read by the same code on
// every system: the answer is the one Windows gives.

#include "gtest/gtest.h"
#include "nsCOMPtr.h"
#include "nsIURI.h"
#include "nsNetUtil.h"
#include "nsString.h"

static nsCString SpecOf(const char* aSpec, const char* aBase = nullptr) {
  nsCOMPtr<nsIURI> base;
  if (aBase && NS_FAILED(NS_NewURI(getter_AddRefs(base), aBase))) {
    return "no base"_ns;
  }
  nsCOMPtr<nsIURI> uri;
  if (NS_FAILED(
          NS_NewURI(getter_AddRefs(uri), aSpec, base.get()))) {
    return "no URI"_ns;
  }
  nsAutoCString spec;
  if (NS_FAILED(uri->GetSpec(spec))) {
    return "no spec"_ns;
  }
  return nsCString(spec);
}

TEST(TestStealthFileDriveURL, ADriveLetterAloneIsADirectory)
{
  EXPECT_STREQ(SpecOf("file:///Y:").get(), "file:///Y:/");
  EXPECT_STREQ(SpecOf("file:///y:").get(), "file:///y:/");
  EXPECT_STREQ(SpecOf("file:///c:").get(), "file:///c:/");
  EXPECT_STREQ(SpecOf("file:///C|").get(), "file:///C:/");
  EXPECT_STREQ(SpecOf("//d:", "file:///C:/a/b").get(), "file:///d:/");
}

TEST(TestStealthFileDriveURL, ALongerPathIsReadAsBefore)
{
  EXPECT_STREQ(SpecOf("file:///C|/a").get(), "file:///C:/a");
  EXPECT_STREQ(SpecOf("file:///Y:/..").get(), "file:///");
  EXPECT_STREQ(SpecOf("file:///tmp/ab").get(), "file:///tmp/ab");
}
