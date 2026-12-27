/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef StealthHtmlClipboard_h_
#define StealthHtmlClipboard_h_

// text/html on the GTK clipboard, shaped as a Windows Firefox
// shapes it. Windows writes CF_HTML (nsDataObj::BuildPlatformHTML): the fragment
// wrapped in <html><body> with the StartFragment/EndFragment comments, after a
// header of offsets. It reads text/html without the header and with LF line
// breaks, and hands the editor the whole CF_HTML as kNativeHTMLMime, from which
// the editor takes the fragment alone. A page sees both: the envelope in the
// paste event and in clipboard.read(), the bare fragment in a contenteditable.

#include "mozilla/AlreadyAddRefed.h"
#include "mozilla/Span.h"
#include "nsCOMPtr.h"
#include "nsString.h"

class nsISupports;
namespace mozilla {
class RetrievalContext;
}
typedef struct _GdkAtom* GdkAtom;  // as <gdk/gdktypes.h> declares it

namespace mozilla::widget {

// Wraps the HTML that Firefox is about to write as Windows does.
void StealthWrapHTMLFragment(nsAString& aHTML);

// The same, on a copy.
nsString StealthWrappedHTMLFragment(const nsAString& aHTML);

// The line breaks of a decoded CF_HTML, as
// nsPrimitiveHelpers::CreatePrimitiveForCFHTML converts them on Windows.
// Returns aDecoded.
bool StealthCFHTMLLineBreaks(nsAString& aHTML, bool aDecoded);

// The read of kNativeHTMLMime from the text/html of the clipboard. False, and
// aResult untouched, for any other flavor or without a clipboard.
bool StealthReadNativeHTML(mozilla::RetrievalContext* aContext,
                           const nsACString& aFlavor, int32_t aWhichClipboard,
                           nsCOMPtr<nsISupports>* aResult);

// The CF_HTML (header and body) of the text/html bytes of the clipboard.
// False when they cannot be decoded or there are none.
bool StealthBuildNativeHTML(Span<const char> aData, nsACString& aOut);

// The same, as the primitive of kNativeHTMLMime; null when there is nothing.
already_AddRefed<nsISupports> StealthNativeHTMLData(Span<const char> aData);

// True for kNativeHTMLMime against the text/html target, which GTK offers.
bool StealthTargetGivesNativeHTML(const nsACString& aFlavor, GdkAtom aTarget);

}  // namespace mozilla::widget

#endif  // StealthHtmlClipboard_h_
