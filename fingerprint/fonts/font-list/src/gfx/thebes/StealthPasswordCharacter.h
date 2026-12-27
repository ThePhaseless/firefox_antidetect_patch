/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHPASSWORDCHARACTER_H
#define GFX_STEALTHPASSWORDCHARACTER_H

// The password character (every platform).
//
// A page reads the width of a password field, and the width is the width of its
// mask character. Windows masks with U+25CF, a constant of its code. Linux does
// not have one: GTK's look and feel asks a GtkEntry for "invisible-char", which
// is a question about the fonts of the configuration (with none, GTK answers
// '*' and the field is 249 px wide where Windows' is 387: 40 characters, Arial
// 16px), and the headless look and feel answers U+2022 (224 px). The answer is
// therefore Windows' constant, given by mozilla::LookAndFeel before any
// platform look and feel is asked.
//
// widget/windows/nsLookAndFeel.cpp:870-873, GetPasswordCharacterImpl:
// `return UNICODE_BLACK_CIRCLE_CHAR;` with UNICODE_BLACK_CIRCLE_CHAR 0x25cf.
inline constexpr char16_t kStealthWindowsPasswordCharacter = 0x25CF;

// The answer of mozilla::LookAndFeel::GetPasswordCharacter.
inline char16_t StealthPasswordCharacter() {
  return kStealthWindowsPasswordCharacter;
}

#endif  // GFX_STEALTHPASSWORDCHARACTER_H
