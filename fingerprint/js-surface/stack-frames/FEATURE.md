# fingerprint/js-surface/stack-frames

Category: spoof
Prefs: none read directly
Test: gtest suite `StealthStackFrames` (`dom/base/test/gtest/TestStealthStackFrames.cpp`), named hook by hook below; wrapper `tests/test_a_page_cannot_probe_the_juggler_e2e.py::test_no_stack_a_page_reads_names_the_juggler` (end to end, not proof of one hook by itself); node `juggler/tests/not_a_chrome_package.test.mjs` ("the stack filter skips the prefix the build installs under": the literal of the header equals the path the build installs Juggler under)

## What it does

A page reads two things about the automation in a stack, and this feature removes both.

1. Frames of Juggler's own scripts (`resource://gre/modules/juggler/...`) appear in no stack string a page can read. The filter is by the URL prefix of the frame's source (`juggler/moz.build` owns that path; the node test pins the literal to it).
2. The world Juggler runs a page's script in (a `hybridXrays` sandbox of the page's principal over the page's window) has the page's principal, so a page function that the world calls would read the world's frames in `new Error().stack` and its function in `.caller`. A browser with an extension content script shows neither. Such a realm has a stack principal, an ExpandedPrincipal of the page's alone, kept in the realm apart from its own principal, which still decides wrappers, Xrays and DOM access.

A frame is tagged with the stack principal when a stack is captured; a stack string or a frame read by the world uses it, so the world still sees its own frames. A value stored on an object when it is made (`fileName`, `lineNumber`, `columnNumber` of an Error, the string of `Error.captureStackTrace`) is read by anyone, so it is taken with the realm's own principal and holds the page's frames only. A realm without a stack principal, which is every page realm, gets Mozilla's own values.

## Hooks in Mozilla files

`js/src/vm/SavedStacks.cpp`:

- `#include "vm/StealthStackFrames.h"` after Mozilla's includes.
- `BuildStackString`, the two places where the walk takes a frame to show: `UnwrapSavedFrame` of the first frame is `StealthUnwrapVisibleFrame`, and `js::GetFirstSubsumedFrame` of the next is `StealthFirstVisibleFrame`, each with Mozilla's arguments. Test: `JugglersFrameIsNotInTheStackAPageReads`.
- `SavedStacks::insertFrames` tags a frame with `StealthTagPrincipals(iter.realm())->principals()`. Test: `APageChainKeepsItsThreeFramesWhenTheWorldStartedIt`.

Port note: the two renamed calls stay where Mozilla's walk takes the first and the next frame, with Mozilla's arguments.

`js/src/vm`, the stack principal:

- `Realm.h`: `#include "vm/StealthStackPrincipal.h"` and the member `StealthStackPrincipal mStealthStack;` after `setPrincipals`. Test: `APageFunctionTheWorldCallsReadsOnlyThePagesFramesInTheStack`.
- `ErrorObject.cpp`, `ErrorObject::getStack_impl`: the realm of `->principals()` is `StealthObserverPrincipals(cx, <realm>)`. Test: `AnErrorTheWorldThrowsCarriesTheWorldsFrameForTheWorldAndNotForThePage`.
- `FrameIter.cpp`: `#include "vm/StealthStackObserver.h"`, and `principalsSubsumeFrame` compares with `StealthTagPrincipals(realm())->principals()`. Test: `AnErrorAPageCanReadNeverCarriesALocationOfTheWorld`, `TheCallerTheEngineDescribesForTheWorldsErrorsIsNeverTheWorld`.
- `JSFunction.cpp`: the same include, and `CallerGetterImpl` reads `StealthCallerSeenBy(cx, CheckedUnwrapStatic(caller))`. Test: `ThePagesFunctionReadsNullAsTheCallerOfAFunctionOfTheWorld`.

`dom/base/test/gtest/moz.build` registers the test, after Mozilla's list. The sandbox sets the stack principal through the hook of `automation/hybrid-xrays`.

## Copies of Mozilla code

`StealthSubsumes` repeats the test of `SavedFrameSubsumedByPrincipals`, which is file-static in `SavedStacks.cpp` (row `stack-frame-subsumes` of the mirror ledger).

## Our own files

- `js/src/vm/StealthStackFrames.h`
- `js/src/vm/StealthStackObserver.h`
- `js/src/vm/StealthStackPrincipal.h`: the slot of the realm. Its destructor gives the reference back with the context the slot was set with, when the realm is deleted (`Realm::destroy`, or `GCRuntime::finish` for a realm still there when the runtime goes). A missing release only leaks a reference, which no page reads; no test covers it.
- `dom/base/test/gtest/TestStealthStackFrames.cpp`

## Shape

chosen: hooks=12 files=6 removed=6 conflicts=0; a release call in the destroy function of the realm: hooks=13 files=7 removed=6 conflicts=0; why the slot is a member of the realm and its destructor gives the reference back, so `js/src/gc/GC.cpp` stays untouched.

The other shape adds one call as the first statement of `Realm::destroy` (`js/src/gc/GC.cpp`). `Realm::destroy` ends with `gcx->deleteUntracked(this)`, which runs the member destructors once, on the same thread; a realm without a stack principal has nothing to release.
