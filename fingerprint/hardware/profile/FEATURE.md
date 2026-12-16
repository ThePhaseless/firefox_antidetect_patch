# fingerprint/hardware/profile

Category: spoof
Prefs: zoom.stealth.max_touch_points
Test: wrapper e2e `tests/test_hardware_values_are_declared_e2e.py::test_max_touch_points_is_the_pinned_count_while_the_engine_is_active`, `tests/test_fingerprint_surface.py::test_pin_max_touch_points_lands_in_navigator` (to be written); core `invisible_core/tests/test_prefs.py` (the `max_touch_points` pref). The core count of `hardwareConcurrency` is the folder fingerprint/hardware/concurrency's.

## What it does

`navigator.maxTouchPoints` answers the value the core declares: the pref `zoom.stealth.max_touch_points` when the engine is on and the caller is not System, after `StealthAssertDeclarationsComplete()`. A literal 0 would be right for the desktop GPU personas we ship, but wrong in shape: a constant buried in C++ is not pinnable, not inspectable and not overridable through `extra_prefs`, so a touchscreen persona such as a Surface or a 2-in-1 would need a rebuild. It is `HardwareProfile.max_touch_points`, at the same level as every other surface. The pref defaults to -1, so a build launched without invisible_core keeps Mozilla's answer. 0 is a valid declared value, hence the out parameter of the hook function.

`navigator.hardwareConcurrency` has no hook here: the declared count is answered where it is born, by the guard in `RuntimeService::ClampedHardwareConcurrency` (folder `fingerprint/hardware/concurrency`), which `Navigator::HardwareConcurrency` asks.

The logic is in `dom/base/StealthHardwareProfile.h` (header-only on purpose, like the other dom/base hooks of the series: its one includer is `Navigator.cpp`, so no line is added to `dom/base/moz.build`): `StealthMaxTouchPoints(CallerType, uint32_t*)`. The header includes `StealthDeclarationGate.h` and `StaticPrefs_zoom.h`, which `Navigator.cpp` does not include itself.

## Hooks in Mozilla files

All in `dom/base/Navigator.cpp`:

- Registration: `#include "StealthHardwareProfile.h"` in a block of ours after Mozilla's includes.
- Anchor, in `Navigator::MaxTouchPoints` right after the Responsive Design Mode branch (`if (bc && bc->Top()->InRDMPane()) { return ...GetMaxTouchPointsOverride(); }`): `if (uint32_t stealthTouch; StealthMaxTouchPoints(aCallerType, &stealthTouch)) return stealthTouch;`. It is an anchor only by position: at the top of the function a page in an RDM pane of an engine-on browser would read the declared value instead of the devtools override, a different result in that one case.

Port note: the MaxTouchPoints anchor needs Mozilla's RDM branch to stay before the resist-fingerprinting check; if the RDM branch moves, the hook follows it.
