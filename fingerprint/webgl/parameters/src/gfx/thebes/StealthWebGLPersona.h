/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHWEBGLPERSONA_H
#define GFX_STEALTHWEBGLPERSONA_H

#include "mozilla/StaticPrefs_zoom.h"
#include "nsDependentSubstring.h"
#include "nsString.h"

namespace mozilla {
namespace gfx {

/**
 * The GPU a page reads, declared as ONE pref: zoom.stealth.webgl.persona, three
 * lines `renderer=<text>`, `vendor=<text>` and `int_params=ENUM|value,...`
 * (one `\n` between them), in place of the three prefs this used to be.
 *
 * Why one: the persona file can change the GPU while the browser runs, and a
 * pref reaches a content process as one message in one task of that process
 * (ContentChild::RecvPreferenceUpdate, ContentChild.cpp:2288, then
 * Preferences::SetPreference). Three prefs were three messages, and a page that
 * read the renderer and then the parameters in one task could read the GPU of
 * the old declaration with the parameters of the new one.
 *
 * THE EXACT LIMIT. The one value holds for every SINGLE reading, and a reading
 * is one call: StealthReadWebGLPersona copies the pref under its lock and
 * parses the copy, so a call of getParameter answers from one value of the
 * declaration, never from the renderer of one and the parameters of another.
 * What is guaranteed beyond one reading depends on the thread:
 *  - the thread of the window: the pref is written on this thread, by the
 *    message above, so it does not change inside one task of the event loop (a
 *    task that spins a nested event loop, a synchronous XHR or a modal dialog,
 *    lets the message run and is no exception to rely on). Two getParameter
 *    calls in the same task read the same declaration: "never a mixed pair"
 *    holds for the window inside a task.
 *  - a worker: the pref is read from the worker's own thread under the lock
 *    while the window's thread may write it, so two getParameter calls in the
 *    same task may fall either side of a change. Every single answer is one of
 *    the two declared GPUs, the old or the new, whole; a pair taken by two
 *    calls can be (old, new).
 *  - the content processes receive the message at different moments: a frame of
 *    another site may read the old GPU for a few milliseconds while the window
 *    reads the new one.
 * The answer to getParameter(RENDERER or UNMASKED_*) also looks up the int
 * table once more after it (StealthWebGLParameterOverride, StealthWebGLParams.cpp
 * :205): a second reading of the pref, which replaces the answer only if the
 * declared int table has an entry for that parameter, and a declaration holds
 * integer parameters only, never RENDERER or UNMASKED_*.
 *
 * A line that is missing is an empty value, which the readers take as "not
 * declared" (the host's own strings); the launch gate refuses a declaration
 * without a renderer or a vendor. A key that is not one of the three, a line
 * with no `=` and a repeated key (the first wins) are skipped.
 */
struct StealthWebGLPersona {
  nsCString mRenderer;
  nsCString mVendor;
  nsCString mIntParams;
};

inline StealthWebGLPersona StealthParseWebGLPersona(const nsACString& aText) {
  StealthWebGLPersona persona;
  bool seenRenderer = false, seenVendor = false, seenIntParams = false;
  nsCString text(aText);
  int32_t start = 0;
  while (start <= int32_t(text.Length())) {
    int32_t end = text.FindChar('\n', start);
    if (end < 0) {
      end = int32_t(text.Length());
    }
    nsAutoCString line(Substring(text, start, end - start));
    line.Trim("\r");
    start = end + 1;
    const int32_t equals = line.FindChar('=');
    if (equals <= 0) {
      continue;
    }
    const nsAutoCString key(Substring(line, 0, equals));
    const nsAutoCString value(Substring(line, equals + 1));
    if (key.EqualsLiteral("renderer") && !seenRenderer) {
      persona.mRenderer = value;
      seenRenderer = true;
    } else if (key.EqualsLiteral("vendor") && !seenVendor) {
      persona.mVendor = value;
      seenVendor = true;
    } else if (key.EqualsLiteral("int_params") && !seenIntParams) {
      persona.mIntParams = value;
      seenIntParams = true;
    }
  }
  return persona;
}

// The one reader of a "name|value,name|value" table of the declaration (the
// WebGL parameters and shader precisions). The first entry of a name decides.
inline bool StealthFindParamEntry(const nsACString& aTable,
                                  const nsACString& aName,
                                  nsACString& aValueOut) {
  const int32_t length = int32_t(aTable.Length());
  int32_t start = 0;
  while (start < length) {
    int32_t end = aTable.FindChar(',', start);
    if (end < 0) {
      end = length;
    }
    const nsDependentCSubstring entry(aTable, start, end - start);
    const int32_t bar = entry.FindChar('|');
    if (bar > 0 && Substring(entry, 0, bar).Equals(aName)) {
      aValueOut = Substring(entry, bar + 1);
      return true;
    }
    start = end + 1;
  }
  return false;
}

// The one reading: the pref copied under its lock, parsed after. Any thread.
inline StealthWebGLPersona StealthReadWebGLPersona() {
  nsAutoCString text;
  {
    auto lock = StaticPrefs::zoom_stealth_webgl_persona();
    text = *lock;
  }
  return StealthParseWebGLPersona(text);
}

}  // namespace gfx
}  // namespace mozilla

#endif  // GFX_STEALTHWEBGLPERSONA_H
