/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHHBFACE_H
#define GFX_STEALTHHBFACE_H

// The guard against a dangling hb_face_t*, on a type of OURS.
//
// gfxFontEntry::GetHBFace() returns an AutoHBFace BY VALUE: an RAII object that
// releases the face when it dies. Converting the returned temporary to a raw
// pointer leaves the pointer dangling at the end of that statement (this was
// the use-after-free of StealthDesignFontAccess::GetFont). Code of ours that
// needs a face takes it through StealthGetHBFace instead: the result converts
// to hb_face_t* only while it is a named object, and the conversion of a
// temporary is a compile error. Mozilla's AutoHBFace and its callers stay the
// tag's.

#include <stddef.h>

#include "gfxFontEntry.h"
#include "harfbuzz/hb.h"
#include "mozilla/Attributes.h"

class MOZ_STACK_CLASS StealthHBFace {
 public:
  // The member is built from the returned prvalue (C++17 guaranteed elision):
  // AutoHBFace is neither copyable nor movable, and needs to be neither.
  explicit StealthHBFace(gfxFontEntry* aEntry) : mFace(aEntry->GetHBFace()) {}

  operator hb_face_t*() const& { return mFace; }
  operator hb_face_t*() const&& = delete;

  StealthHBFace(const StealthHBFace&) = delete;
  StealthHBFace(StealthHBFace&&) = delete;
  StealthHBFace& operator=(const StealthHBFace&) = delete;
  StealthHBFace& operator=(StealthHBFace&&) = delete;

  // Stack only: no heap object, so its lifetime is the scope's.
  static void* operator new(size_t) = delete;
  static void* operator new[](size_t) = delete;

 private:
  gfxFontEntry::AutoHBFace mFace;
};

// aEntry->GetHBFace() (virtual) held by a StealthHBFace. Use as
// `const auto face(StealthGetHBFace(entry));` and pass `face` where an
// hb_face_t* is wanted; the returned prvalue is built in place (no move).
inline StealthHBFace StealthGetHBFace(gfxFontEntry* aEntry) {
  return StealthHBFace(aEntry);
}

#endif  // GFX_STEALTHHBFACE_H
