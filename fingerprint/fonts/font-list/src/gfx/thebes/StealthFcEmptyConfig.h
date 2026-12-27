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
// Called at the start of gfxFcPlatformFontList's constructor, and by
// StealthFcEmptyConfigForGtk below, whichever runs first.
FcConfig* StealthFcEmptyConfig();

// The same configuration for a process that runs GTK: it holds one application
// font, the regular face of the declared interface font (Segoe UI, a bundle
// file in <GRE>/fonts). GTK needs one: with no font at all, Pango 1.48 (RHEL 9)
// crashes in pango_shape_with_flags when nsLookAndFeel creates its widgets.
// One file and not the directory, whose scan costs startup time. The font is
// added only when the configuration holds no application font, so once. If the
// file cannot be added, a line goes to the log and the configuration stays
// empty: never the host's fonts.
//
// The page's font list does not read it: StealthPopulateSharedList fills the
// list from the manifest and returns before fontconfig is read.
//
// Called at the top of nsLookAndFeel's constructor, before its FcInit(). A
// content process has no nsLookAndFeel (it gets RemoteLookAndFeel).
FcConfig* StealthFcEmptyConfigForGtk();

#endif  // GFX_STEALTHFCEMPTYCONFIG_H
