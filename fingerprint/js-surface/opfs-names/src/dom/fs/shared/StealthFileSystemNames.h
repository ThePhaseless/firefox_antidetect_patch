/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_dom_fs_StealthFileSystemNames_h
#define mozilla_dom_fs_StealthFileSystemNames_h

#include "nsString.h"

// The names a Windows Firefox refuses in the private file system are refused on
// every build: a page reads it from getFileHandle("a\\b"), a TypeError there.
// IsValidName has the check under XP_WIN; this is the same check everywhere.
static inline bool StealthIsReservedName(const nsAString& aName) {
  return aName.FindChar('\\') != kNotFound;
}

#endif  // mozilla_dom_fs_StealthFileSystemNames_h
