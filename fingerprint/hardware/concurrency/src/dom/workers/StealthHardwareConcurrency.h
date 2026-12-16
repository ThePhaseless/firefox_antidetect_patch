/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_dom_StealthHardwareConcurrency_h
#define mozilla_dom_StealthHardwareConcurrency_h

// The core count a page, a worker and an iframe read from
// navigator.hardwareConcurrency, as the core declares it (pref
// zoom.stealth.hw_concurrency). RuntimeService::ClampedHardwareConcurrency is
// where the count is born (Navigator and WorkerNavigator both ask it), so this
// is the single owner of the count: the host's core count is never read when
// one is declared.
//
// Header-only on purpose: its one includer is RuntimeService.cpp, so no source
// file is registered in dom/workers/moz.build. Do not include it from another
// translation unit.

#include <cstdint>

#include "mozilla/StaticPrefs_zoom.h"

namespace mozilla::dom {

// RuntimeService::ClampedHardwareConcurrency: the declared core count when the
// pref is above 0, answered before the host's core count is read, and before
// the resistFingerprinting branches and dom.maxHardwareConcurrency: a seed is a
// machine. Not gated by the engine: a build launched without invisible_core has
// the pref at -1 and keeps the host's count (answers false). The count goes
// out through a parameter, as the other declared values do.
inline bool StealthClampedHardwareConcurrency(uint32_t* aOut) {
  int32_t hwc = StaticPrefs::zoom_stealth_hw_concurrency();
  if (hwc > 0) {
    *aOut = uint32_t(hwc);
    return true;
  }
  return false;
}

}  // namespace mozilla::dom

#endif  // mozilla_dom_StealthHardwareConcurrency_h
