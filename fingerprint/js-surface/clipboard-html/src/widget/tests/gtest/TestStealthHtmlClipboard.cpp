/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// text/html on the GTK clipboard is what a Windows Firefox 159 writes and reads:
// the envelope of nsDataObj::BuildPlatformHTML, LF line breaks on the read, and
// the CF_HTML the editor takes the fragment from.

#include "gtest/gtest.h"
#include "mozilla/widget/StealthHtmlClipboard.h"
#include "mozilla/widget/nsGtkHtmlUtils.h"
#include "nsString.h"

using namespace mozilla;
using namespace mozilla::widget;

static const char kWritten[] =
    "<html><body>\r\n<!--StartFragment--><p>a</p>\r\n<p>b</p>"
    "<!--EndFragment-->\r\n</body>\r\n</html>";

TEST(StealthHtmlClipboard, WriteWrapsAsWindows)
{
  nsAutoString html(u"<p>a</p>\r\n<p>b</p>"_ns);
  StealthWrapHTMLFragment(html);
  EXPECT_STREQ(NS_ConvertUTF16toUTF8(html).get(), kWritten);
}

TEST(StealthHtmlClipboard, ReadGivesLineFeeds)
{
  nsAutoCString bytes(kHTMLMarkupPrefix);
  bytes.Append(kWritten);
  nsAutoString html;
  ASSERT_TRUE(DecodeHTMLData(Span(bytes.get(), bytes.Length()), html));
  EXPECT_STREQ(NS_ConvertUTF16toUTF8(html).get(),
               "<html><body>\n<!--StartFragment--><p>a</p>\n<p>b</p>"
               "<!--EndFragment-->\n</body>\n</html>");
}

static int32_t Offset(const nsACString& aCFHTML, const char* aKey) {
  const int32_t at = aCFHTML.Find(aKey);
  if (at == kNotFound) {
    return -1;
  }
  return atoi(PromiseFlatCString(aCFHTML).get() + at + strlen(aKey));
}

static void ExpectFragment(const nsACString& aBytes, const char* aFragment) {
  nsAutoCString cfhtml;
  ASSERT_TRUE(StealthBuildNativeHTML(
      Span(aBytes.BeginReading(), aBytes.Length()), cfhtml));
  const int32_t startHTML = Offset(cfhtml, "StartHTML:");
  const int32_t endHTML = Offset(cfhtml, "EndHTML:");
  const int32_t start = Offset(cfhtml, "StartFragment:");
  const int32_t end = Offset(cfhtml, "EndFragment:");
  ASSERT_TRUE(startHTML > 0 && start > startHTML && end >= start);
  EXPECT_EQ(endHTML, static_cast<int32_t>(cfhtml.Length()));
  EXPECT_TRUE(StringBeginsWith(Substring(cfhtml, startHTML), "<html><body>"_ns));
  EXPECT_STREQ(nsAutoCString(Substring(cfhtml, start, end - start)).get(),
               aFragment);
}

TEST(StealthHtmlClipboard, NativeHtmlPointsAtTheFragment)
{
  nsAutoCString bytes(kHTMLMarkupPrefix);
  bytes.Append(kWritten);
  ExpectFragment(bytes, "<p>a</p>\n<p>b</p>");
}

TEST(StealthHtmlClipboard, NativeHtmlWrapsAnotherWriter)
{
  ExpectFragment("<b>x</b>"_ns, "<b>x</b>");
}

TEST(StealthHtmlClipboard, NoDataNoNativeHtml)
{
  nsAutoCString cfhtml;
  EXPECT_FALSE(StealthBuildNativeHTML(Span<const char>(), cfhtml));
}
