/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHFCEMPTYCONFIG_H
#define GFX_STEALTHFCEMPTYCONFIG_H

// Fontconfig without the host (Linux).
//
// Stock Firefox lets fontconfig load the host's configuration: /etc/fonts,
// ~/.config/fontconfig, every font directory they name, the cache directories
// and the FONTCONFIG_* variables. Nothing a page reads may come from the host,
// so the process runs on an empty configuration instead: no configuration
// file, no font directory, no cache directory, no rule. The only fonts in it
// are the ones Firefox adds itself with FcConfigAppFontAddDir, and only when
// gfx.bundled-fonts.activate is not 0; the font list is the bundle's anyway.
//
// The system font options (antialiasing and subpixel order) are not here: they
// come from the declaration, in StealthUpdateSystemFontOptions
// (StealthFcFontList.h).

typedef struct _FcConfig FcConfig;

// Makes an empty configuration the current one, the first time it is called:
// FcConfigCreate (no file is parsed), rescan interval 0 (so neither
// FcInitBringUptoDate nor the font list's update timer ever reloads the system
// configuration), FcConfigSetCurrent. Every later call does nothing and returns
// the same configuration, so the fonts the application added to it stay.
// Never null: when fontconfig cannot create or install it, the process stops
// (MOZ_RELEASE_ASSERT) rather than fall back to the host's configuration.
//
// Called at the top of nsLookAndFeel's constructor, before its FcInit(), and at
// the start of gfxFcPlatformFontList's constructor, whichever runs first.
FcConfig* StealthFcEmptyConfig();

// The password character (Linux).
//
// A page reads the width of a password field, and the width is the width of its
// mask character. Windows masks with U+25CF, a constant of its code. GTK does
// not have one: nsLookAndFeel asks a GtkEntry for "invisible-char", which GTK
// sets to the first of U+25CF, U+2022, U+2731 and '*' that the entry's Pango
// font covers. On the empty configuration above Pango has no font, so GTK
// answers '*' and the field is 249 px wide where Windows' is 387 (40 characters,
// Arial 16px). The answer therefore does not come from GTK: it is Windows'
// constant, given before Mozilla's function reads the entry.
//
// widget/windows/nsLookAndFeel.cpp:870-873, GetPasswordCharacterImpl:
// `return UNICODE_BLACK_CIRCLE_CHAR;` with UNICODE_BLACK_CIRCLE_CHAR 0x25cf.
inline constexpr char16_t kStealthWindowsPasswordCharacter = 0x25CF;

// What a password field is masked with, from plain values: in bundle-only mode
// (the font list is the bundle's and the configuration above is the empty one)
// Windows' constant whatever aOtherCharacter is; otherwise aOtherCharacter, the
// answer of stock Firefox.
char16_t StealthPasswordCharacterCore(bool aBundleOnly,
                                      char16_t aOtherCharacter);

// True when the process answers Windows' constant: always, in this build.
// gfxPlatformFontList::mStealthBundleOnly is a constant true that nothing
// mutates, and the empty configuration is installed unconditionally; the font
// list itself is not asked, because asking initializes it and the look and feel
// is asked before it.
bool StealthAnswersPasswordCharacter();

// The answer of GetPasswordCharacterImpl, both the GTK one and the headless
// one: StealthPasswordCharacterCore for this build. aHeldCharacter is what
// Mozilla's look and feel holds (GTK's "invisible-char", which is 0 until the
// theme is first read, or the headless bullet); it is never answered.
char16_t StealthPasswordCharacter(char16_t aHeldCharacter);

#endif  // GFX_STEALTHFCEMPTYCONFIG_H
