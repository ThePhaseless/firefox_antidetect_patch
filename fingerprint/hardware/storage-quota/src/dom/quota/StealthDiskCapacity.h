/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DOM_QUOTA_STEALTHDISKCAPACITY_H_
#define DOM_QUOTA_STEALTHDISKCAPACITY_H_

#include <cstdint>

#include "mozilla/Preferences.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "mozilla/dom/quota/QuotaManager.h"
#include "mozilla/ipc/BackgroundParent.h"
#include "nsIFile.h"
#include "nsIThread.h"
#include "nsThreadUtils.h"

namespace mozilla::dom::quota {

// The declared size of the volume that holds the profile, in KiB. Unset (0 or
// less) leaves the host's volume.
constexpr char kStealthDiskCapacityPref[] =
    "zoom.stealth.storage.disk_capacity_kib";

// Where the quota manager asks the system for the size of the volume: every
// limit it derives (group, global, persistent origin) starts from this number.
// Called by GetTemporaryStorageLimit (ActorsParent.cpp); see
// fingerprint/hardware/storage-quota/FEATURE.md.
inline int64_t StealthDiskCapacity(int64_t aHostCapacity) {
  const int32_t kib = StaticPrefs::zoom_stealth_storage_disk_capacity_kib();
  return kib > 0 ? int64_t(kib) * 1024 : aHostCapacity;
}

// The persona changes the pref in a running browser: this is the one place
// that computes the limit again, with Mozilla's own function, and writes it
// where the quota manager computed it first (its IO thread, under its mutex).
struct StealthDiskCapacityWatch {
  using LimitFn = Result<int64_t, nsresult> (*)(nsIFile&);

  static void Start(LimitFn aLimit) {
    static LimitFn sLimit = nullptr;
    if (sLimit) {
      return;
    }
    sLimit = aLimit;
    Preferences::RegisterCallback(
        [](const char*, void*) {
          // The quota manager belongs to the background thread.
          nsCOMPtr<nsISerialEventTarget> owner =
              ::mozilla::ipc::BackgroundParent::GetBackgroundThread();
          if (!owner) {
            return;
          }
          (void)owner->Dispatch(
              NS_NewRunnableFunction("StealthDiskCapacity::Owner", [] {
                QuotaManager* manager = QuotaManager::Get();
                // Get() answers until the shutdown is over, and the shutdown
                // joins the IO thread (spinning this thread) after it has set
                // the flag.
                if (!manager || QuotaManager::IsShuttingDown()) {
                  return;
                }
                // The manager outlives its IO thread.
                (void)manager->IOThread()->Dispatch(NS_NewRunnableFunction(
                    "StealthDiskCapacity::IO",
                    [manager] { Reload(*manager, sLimit); }));
              }));
        },
        nsDependentCString(kStealthDiskCapacityPref));
  }

  static void Reload(QuotaManager& aManager, LimitFn aLimit) {
    // Before the temporary storage is initialized there is nothing to write:
    // the initialization reads the pref itself.
    if (!aManager.IsTemporaryStorageInitializedInternal()) {
      return;
    }
    nsCOMPtr<nsIFile> storageDir;
    if (NS_FAILED(NS_NewLocalFile(aManager.GetStoragePath(),
                                  getter_AddRefs(storageDir)))) {
      return;
    }
    auto limit = aLimit(*storageDir);
    if (limit.isErr()) {
      return;
    }
    MutexAutoLock lock(aManager.mQuotaMutex);
    aManager.mTemporaryStorageLimit = limit.unwrap();
  }
};

// Called once, on the main thread, when the quota manager's observer starts.
inline void StealthWatchDiskCapacity(StealthDiskCapacityWatch::LimitFn aLimit) {
  StealthDiskCapacityWatch::Start(aLimit);
}

}  // namespace mozilla::dom::quota

#endif  // DOM_QUOTA_STEALTHDISKCAPACITY_H_
