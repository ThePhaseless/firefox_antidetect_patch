# fingerprint/hardware/storage-quota

Category: spoof
Prefs: zoom.stealth.storage.disk_capacity_kib
Test: gtest:StealthDiskCapacity.TheDeclaredSizeInBytes, gtest:StealthDiskCapacity.UnsetPrefKeepsTheHostsVolume (the pure function); wrapper:tests/test_the_storage_quota_is_the_one_the_browser_enforces_e2e.py (the wiring: what a page reads is what a write meets, and a change in the persona file moves it)

## What it does

The quota manager starts from the size of the volume that holds the profile. With `zoom.stealth.storage.disk_capacity_kib` > 0 (KiB, declared by the launcher) it starts from that size, so every limit it derives (group, global, persistent origin) follows Mozilla's own formulas: the quota a page reads from `navigator.storage.estimate()` is the one a write is refused at. With the pref unset (-1) the host's volume is used. A change of the pref in a running browser computes the limit again.

## Hooks in Mozilla files

Own code in `dom/quota/StealthDiskCapacity.h` (header only).

- registration, `dom/quota/ActorsParent.cpp`: `#include "StealthDiskCapacity.h"` in our block.
- rewire, `GetTemporaryStorageLimit`: `diskCapacity = StealthDiskCapacity(diskCapacity);` right after Mozilla asks the file for the size of its volume.
- notice, `QuotaManager::Observer::Initialize`: `StealthWatchDiskCapacity(&GetTemporaryStorageLimit);` registers the pref callback once, on the main thread. The callback goes to the background thread, then to the quota IO thread, calls Mozilla's function again and writes the limit under `mQuotaMutex`; nothing is done during the shutdown or before the temporary storage is initialized.
- member, `dom/quota/QuotaManager.h`: `friend struct StealthDiskCapacityWatch;` so that the callback can write the limit.
- registration, `dom/quota/test/gtest/moz.build`: `UNIFIED_SOURCES += ["TestStealthDiskCapacity.cpp"]`.

## Why the override exists

The quota is a function of the size of the disk (Mozilla takes a share of it, capped per group), so a page reads the host's disk on a small volume. The launcher declares a volume that gives the declared quota, and the browser enforces what it reports.

## Shape

chosen: hooks=5 files=3 removed=0 conflicts=0; the core writes the fixed temporary storage limit of Mozilla: hooks=3 files=2 removed=0 conflicts=0; why the core would copy the formula of Mozilla, and the live change would still need a hook in the same file.

The other shape would set dom.quotaManager.temporaryStorage.fixedLimit to what GetTemporaryStorageLimit (dom/quota/ActorsParent.cpp) computes from the declared capacity: half of it, with its bounds.
That function returns the fixed limit without reading the disk, and nothing computes it again when the preference changes during a session.
