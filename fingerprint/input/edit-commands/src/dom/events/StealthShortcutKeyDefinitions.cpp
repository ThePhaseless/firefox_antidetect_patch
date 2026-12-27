/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The shortcut table of Firefox on Windows, compiled for the GTK build.
// ShortcutKeyDefinitions.cpp picks its rows by platform macro, so it is read
// here as a Windows build reads it: no row is copied, and a row Mozilla adds or
// changes comes with the next build. ShortcutKeys.h comes first, so that the
// macros change only what the table itself picks.
#include "ShortcutKeys.h"

#undef MOZ_WIDGET_GTK
#define XP_WIN 1

#include "ShortcutKeyDefinitions.cpp"
