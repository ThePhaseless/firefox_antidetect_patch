/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DOM_BASE_STEALTHORIENTATIONBRANCH_H
#define DOM_BASE_STEALTHORIENTATIONBRANCH_H

// 1 where screen.orientation.lock() ends in ScreenOrientation::LockInternal
// without reaching the hal. Mozilla leaves out Windows and Android; the Linux
// build leaves GTK out too, so that it runs the code Windows runs.
#if !defined(MOZ_WIDGET_ANDROID) && !defined(XP_WIN) && !defined(MOZ_WIDGET_GTK)
#  define STEALTH_ORIENTATION_LOCK_ENDS_IN_DOM 1
#else
#  define STEALTH_ORIENTATION_LOCK_ENDS_IN_DOM 0
#endif

#endif
