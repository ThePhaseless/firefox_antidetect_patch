/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/widget/StealthHtmlClipboard.h"

#include <gtk/gtk.h>

#include "mozilla/widget/nsGtkHtmlUtils.h"
#include "nsClipboard.h"
#include "nsCOMPtr.h"
#include "nsPrimitiveHelpers.h"
#include "nsXPCOM.h"

namespace mozilla::widget {

// STEALTH-MIRROR(buildplatformhtml) nsDataObj::BuildPlatformHTML,
// widget/windows/nsDataObj.cpp: the body around the fragment, and the header
// StealthBuildNativeHTML writes. The function is a member of a class that only
// the Windows build compiles, so it cannot be called here.
static constexpr char16_t kStartFragment[] = u"<!--StartFragment-->";
static constexpr char16_t kEndFragment[] = u"<!--EndFragment-->";

void StealthWrapHTMLFragment(nsAString& aHTML) {
  aHTML.Insert(u"<html><body>\r\n<!--StartFragment-->"_ns, 0);
  aHTML.AppendLiteral(u"<!--EndFragment-->\r\n</body>\r\n</html>");
}

nsString StealthWrappedHTMLFragment(const nsAString& aHTML) {
  nsString html(aHTML);
  StealthWrapHTMLFragment(html);
  return html;
}

bool StealthCFHTMLLineBreaks(nsAString& aHTML, bool aDecoded) {
  aHTML.ReplaceSubstring(u"\r\n"_ns, u"\n"_ns);
  return aDecoded;
}

bool StealthBuildNativeHTML(Span<const char> aData, nsACString& aOut) {
  nsAutoString html;
  if (aData.IsEmpty() || !DecodeHTMLData(aData, html)) {
    return false;
  }
  // A writer that is not Firefox may not have put the fragment markers that a
  // Windows application puts in its CF_HTML.
  if (html.Find(kStartFragment) == kNotFound ||
      html.RFind(kEndFragment) < html.Find(kStartFragment)) {
    StealthWrapHTMLFragment(html);
  }
  NS_ConvertUTF16toUTF8 body(html);
  const int32_t startMarker = body.Find("<!--StartFragment-->");
  const int32_t endFragment = body.RFind("<!--EndFragment-->");
  if (startMarker == kNotFound || endFragment == kNotFound) {
    return false;
  }
  const size_t startFragment = startMarker + strlen("<!--StartFragment-->");

  // The header of nsDataObj::BuildPlatformHTML, with the same widths.
  const int width = body.Length() < 9999'0000 ? 8 : 16;
  const size_t headerLength =
      strlen(
          "Version:0.9\r\nStartHTML:\r\nEndHTML:\r\nStartFragment:"
          "\r\nEndFragment:\r\n") +
      4 * width;
  aOut.Truncate();
  aOut.AppendPrintf(
      "Version:0.9\r\nStartHTML:%0*zu\r\nEndHTML:%0*zu"
      "\r\nStartFragment:%0*zu\r\nEndFragment:%0*zu\r\n",
      width, headerLength, width, headerLength + body.Length(), width,
      headerLength + startFragment, width,
      headerLength + static_cast<size_t>(endFragment));
  aOut.Append(body);
  return true;
}

already_AddRefed<nsISupports> StealthNativeHTMLData(Span<const char> aData) {
  nsAutoCString cfhtml;
  if (!StealthBuildNativeHTML(aData, cfhtml)) {
    return nullptr;
  }
  nsCOMPtr<nsISupports> wrapper;
  nsPrimitiveHelpers::CreatePrimitiveForData(
      nsLiteralCString(kNativeHTMLMime), cfhtml.BeginReading(), cfhtml.Length(),
      getter_AddRefs(wrapper));
  return wrapper.forget();
}

bool StealthReadNativeHTML(mozilla::RetrievalContext* aContext,
                           const nsACString& aFlavor, int32_t aWhichClipboard,
                           nsCOMPtr<nsISupports>* aResult) {
  if (!aContext || !aFlavor.EqualsLiteral(kNativeHTMLMime)) {
    return false;
  }
  auto html = aContext->GetClipboardData(kHTMLMime, aWhichClipboard);
  *aResult = html ? StealthNativeHTMLData(html.AsSpan()) : nullptr;
  return true;
}

bool StealthTargetGivesNativeHTML(const nsACString& aFlavor, GdkAtom aTarget) {
  return aFlavor.EqualsLiteral(kNativeHTMLMime) &&
         aTarget == gdk_atom_intern(kHTMLMime, FALSE);
}

}  // namespace mozilla::widget
