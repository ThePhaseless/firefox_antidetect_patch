# fingerprint/hardware/concurrency

Category: spoof
Prefs: zoom.stealth.hw_concurrency
Test: gtest `StealthHardwareConcurrency.RuntimeServiceAnswersTheDeclaredCountAtBirth` (dom/base/test/gtest/TestStealthHardwareConcurrency.cpp: the host count plus 8 is declared, the service answers it for every resistFingerprinting combination, and Firefox's own value with the pref at -1); wrapper e2e `tests/test_hardware_values_are_declared_e2e.py::test_hardware_concurrency_is_the_declared_count_in_the_page_the_worker_and_the_iframe`; also `tests/test_fingerprint_consistency.py::test_worker_hardwareConcurrency_matches_main` and `::test_iframe_hardwareConcurrency_matches_window`, `tests/test_fingerprint_surface.py` (`navigator.hardwareConcurrency` pin)

## What it does

`navigator.hardwareConcurrency` answers the core count the core declares in `zoom.stealth.hw_concurrency`, in the page, in its workers and in its iframes: they read one value, and none of them reads the host's count.

The count is answered where it is born: a guard at the top of `RuntimeService::ClampedHardwareConcurrency`, the one place the window (`Navigator::HardwareConcurrency`) and the workers (`WorkerNavigator::HardwareConcurrency`) ask for the host's CPU count. The guard answers the pref when it is above 0, before `PR_GetNumberOfProcessors` is read and before the resistFingerprinting branches and `dom.maxHardwareConcurrency`: a seed is a machine. It has no engine gate: a build launched without invisible_core has the pref at -1 and keeps Firefox's own path. Neither `Navigator.cpp` nor `WorkerNavigator.cpp` carries a line of ours; the count has one owner.

The internal thread pools (JS helpers, Stylo, WebRender, decoders) stay on the host count: a page can only time them, never read their size.

The logic is in `dom/workers/StealthHardwareConcurrency.h` (header-only on purpose: its one includer is `RuntimeService.cpp`, so no line is added to `dom/workers/moz.build`): `StealthClampedHardwareConcurrency(uint32_t*)` answers false when the pref is not above 0 and otherwise fills its out parameter. The header includes `mozilla/StaticPrefs_zoom.h`, which `RuntimeService.cpp` does not include itself.

## Hooks in Mozilla files

- `dom/workers/RuntimeService.cpp`:
  - registration: `#include "StealthHardwareConcurrency.h"` in a block of ours after Mozilla's includes;
  - guard, first statement of `RuntimeService::ClampedHardwareConcurrency`: `if (uint32_t stealth; StealthClampedHardwareConcurrency(&stealth)) return stealth;`
- `dom/base/test/gtest/moz.build`: registration of the gtest, `UNIFIED_SOURCES += ["TestStealthHardwareConcurrency.cpp"]`, after the lines of the other folders.

Explanation of the hook, kept here and not in the Mozilla file:

> Stealth: return the declared core count if the pref is set, where the count is born

## Shape

chosen: hooks=3 files=2 removed=0 conflicts=0; a guard in the window getter and in the worker getter: hooks=5 files=3 removed=0 conflicts=0; why `RuntimeService.ClampedHardwareConcurrency` is the one place where both getters ask for the count, so there is one guard and one owner.

The numbers of the other shape are an estimate: an include and a guard in `Navigator.cpp` and in `WorkerNavigator.cpp`, plus the line of the gtest. At a port the guard stays the first statement of the function. It falls if a getter reads the count of the host by another way.
