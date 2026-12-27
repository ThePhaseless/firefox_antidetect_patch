/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef netwerk_base_StealthFileDriveURL_h
#define netwerk_base_StealthFileDriveURL_h

// The retail browser is the one of Windows: what Mozilla compiles there alone
// for a file: URL (a drive letter that is the whole path is a directory) is
// compiled on every system. A page reads it with new URL, a link or a worker.
#define STEALTH_EVERY_SYSTEM 1

#endif
