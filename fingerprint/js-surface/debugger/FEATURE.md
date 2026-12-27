# fingerprint/js-surface/debugger

Category: other, spoof
Prefs: zoom.stealth.debugger.force_detach (read in JS by ThreadActor.attach, default false, no entry in StaticPrefList.yaml)
Test: gtest:StealthDebugger.* (devtools/shared/heapsnapshot/tests/gtest/TestStealthDebugger.cpp: a Debugger with stealthMode leaves no debugger in the debuggee realm and does not put it in debug mode; attach, removal and collection; the control of each case is the same Debugger without stealthMode; StealthDebugger.RemovingAStealthDebuggeeLeavesTheRealmItsOtherDebugger: removing a stealth debuggee leaves the realm its other debugger), node:juggler/tests/a_forced_detach_returns_before_the_thread_attaches.test.mjs (the guard of attach() runs before any statement of Mozilla's)

## What it does

A Debugger whose object has the property `stealthMode` set to true (Juggler sets it right after `new Debugger()`, juggler/content/Runtime.js, before any addDebuggee) tracks its debuggee globals (`debuggees`, `debuggeeZones`) without being known to their realms: it is not in `Realm::debuggers_` and the realm does not enter debug mode. The realm reports no debuggers (`hasDebuggers()` false), Ion stays enabled and there is no slow native-call path, so a page realm that Juggler debugs is indistinguishable from a never-debugged one. `executeInGlobal` and the teardown at GC use `debuggees` and `debuggeeZones`, not `debuggers_`, so Juggler keeps working.

`stealthMode` is a property of the Debugger object, not a pref. It is read in the debugger's realm, where the object lives, when a global is added. `removeDebuggeeGlobal` can run during a GC sweep, where JS cannot run, and must not erase an entry that was never pushed (`findDebuggerInVector` asserts the entry exists), so it looks for this Debugger in the realm's vector (`StealthDebuggerListed`).

`zoom.stealth.debugger.force_detach`: with the pref true `ThreadActor.attach` returns at once and the thread actor never attaches through this path.

## Hooks in Mozilla files

Each is one line with the marker on the line.

- `devtools/server/actors/thread.js`: guard, the first statement of `ThreadActor.attach`. The pref is read through `Services` (a devtools module of ours would take three hooks instead of one).
- `js/src/debugger/Debugger.cpp`:
  - the include of `debugger/StealthDebugger.h`, in a block of ours after Mozilla's includes;
  - anchor in `Debugger::addDebuggeeGlobal`, after Mozilla's checks (invisible debuggee, compartment, cycle, allocation tracking) and before `AutoRealm ar(cx, global)`: `if (mozilla::StealthDebuggerReadMode(cx, object)) return mozilla::StealthDebuggerTrack(cx, debuggees, debuggeeZones, global);`. A stealth Debugger takes our two steps and returns; every other one runs Mozilla's function unchanged;
  - declared exception, in `removeDebuggeeGlobal`: the unbraced prefix `if (mozilla::StealthDebuggerListed(globalDebuggersVector, this))` before Mozilla's erase from the global's debugger vector, which stays as Mozilla wrote it.
- `devtools/shared/heapsnapshot/tests/gtest/moz.build`: registration of our gtest, above `FINAL_LIBRARY`.

## Copies of Mozilla code

`STEALTH-MIRROR(debugger-track-debuggee)`: `StealthDebuggerTrack` repeats steps (2) and (3) of `addDebuggeeGlobal` (the global in `debuggees`, its zone in `debuggeeZones`, rolled back together). Mozilla has no function that does these two steps alone.

## Our own files

- `js/src/debugger/StealthDebugger.h`, namespace `mozilla`: `StealthDebuggerReadMode` (reads `stealthMode`; a failed read means not stealth), `StealthDebuggerListed` (whether the realm's vector has an entry of this Debugger) and `StealthDebuggerTrack`.
- `devtools/shared/heapsnapshot/tests/gtest/TestStealthDebugger.cpp`, suite `StealthDebugger`. Observables: the cycle check of `addDebuggeeGlobal` (a Debugger living in the debuggee realm that tries to debug the debugger's global finds a cycle only if the debuggee realm has debuggers) and `JS::IsAsyncStackCaptureEnabledForRealm` with async stacks asked of debuggees only (the debug-mode bit of the realm).
- `juggler/tests/a_forced_detach_returns_before_the_thread_attaches.test.mjs`: runs `attach()` of thread.js with a recording `this` and a stub of `Services.prefs`; control with the pref false.

## Shape

chosen: hooks=5 files=3 removed=0 conflicts=0; a member of Debugger that records the stealth attach: hooks=6 files=4 removed=0 conflicts=0; why the realm's vector already says whether this Debugger has an entry there, so the removal asks it and `Debugger.h` stays untouched.

The other shape adds `bool invisibleDebuggee_` to the class in `js/src/debugger/Debugger.h`, written in `Debugger::addDebuggeeGlobal` and read in `removeDebuggeeGlobal` (Debugger.cpp). `StealthDebuggerListed` compares the entries of the vector without running JS, so it also serves a removal made during a GC sweep.
