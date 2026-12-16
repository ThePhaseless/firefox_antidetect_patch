# fingerprint/js-surface/stack-frames

Category: spoof
Prefs: none read directly
Test: gtest `StealthStackFrames.JugglersFrameIsNotInTheStackAPageReads` (`dom/base/test/gtest/TestStealthStackFrames.cpp`: a script named like Juggler's calls a page function that reads `new Error().stack`; the page's frame is in the string, Juggler's is not; red without the hook, green on the base); gtest `StealthStackFrames.TheV8FormatKeepsTheNewlineOfTheLastShownFrameWhenJugglersFramesEndTheStack` (the V8 format of a stack that Juggler's frames end ends as the stack with the top level in a page file does, less its last frame); wrapper `tests/test_a_page_cannot_probe_the_juggler_e2e.py::test_no_stack_a_page_reads_names_the_juggler` (not proof of the hook by itself); node `juggler/tests/not_a_chrome_package.test.mjs` ("the stack filter skips the prefix the build installs under": the literal of the header equals the path the build installs Juggler under); the stack principal: gtest `StealthStackFrames.APageFunctionTheWorldCallsReadsOnlyThePagesFramesInTheStack`, `ThePagesFunctionReadsNullAsTheCallerOfAFunctionOfTheWorld`, `APageChainKeepsItsThreeFramesWhenTheWorldStartedIt`, `AnErrorTheWorldThrowsCarriesTheWorldsFrameForTheWorldAndNotForThePage`, `AnErrorAPageCanReadNeverCarriesALocationOfTheWorld`, `TheCallerTheEngineDescribesForTheWorldsErrorsIsNeverTheWorld` (the page and the hybridXrays world built as Juggler builds them; the stack, `.caller` and the error the page reads; each with its control of a realm that has no stack principal); see REPORT.md for the negative control still to be settled (G6)

## What it does

Juggler's frames (`resource://gre/modules/juggler/...`) appear in no stack string a page can read (`Error.stack`, and every other stack string `BuildStackString` builds for content). A fingerprinting service can detect automation by looking for Juggler's frame sources in `Error.stack`; the filter is by the URL prefix of the frame's source, so it breaks silently if Juggler's resource path changes (`juggler/moz.build` is the owner of that path, and the node test above pins the literal to it).

The logic is in the existing header-only `js/src/vm/StealthStackFrames.h` (no line in `js/src/vm/moz.build`):

- `StealthIsJugglerFrameSource(JSAtom*)`: true when the source starts with the Juggler resource path; false for a null source. Does not GC, does not allocate.
- `StealthUnwrapVisibleFrame(cx, principals, stack, selfHosted, skippedAsync, droppedJuggler = nullptr)`: Mozilla's `js::UnwrapSavedFrame`, then, while the frame is Juggler's, the first subsumed frame of its parent; it gives back the first frame that is not Juggler's. The async flag is the one of the step that found it.
- `StealthFirstVisibleFrame(cx, principals, frame, selfHosted, skippedAsync)`: the next frame of the walk, the first frame from the parent of the frame being shown that the reader may see and that is not Juggler's (it takes the arguments of Mozilla's `js::GetFirstSubsumedFrame` call it replaces). It notes, in a thread-local flag, that it dropped a tail of Juggler's frames after the frame shown.
- `StealthIsLastFrame(bool noNextFrame)`: the V8 format marks the last frame by the absence of a next one and ends every other frame with a newline; it answers the loop's `!nextFrame` as true only when there is no next frame and no tail of Juggler's frames was dropped after this one, so the last frame shown keeps its newline when Juggler's frames end the stack.

The stack principal. The world Juggler runs a page's script in (a sandbox of the page's principal over the page's window, a `hybridXrays` sandbox among them) has the page's principal, so a frame of its code was tagged with the page's principal and a page function that the world calls read the world's frames in `new Error().stack` and its function in `.caller`; a browser with an extension content script shows neither, because that realm has an ExpandedPrincipal the page does not subsume. Such a realm now has a stack principal: an ExpandedPrincipal of the page's alone, kept in the realm (`StealthStackPrincipal`, `js/src/vm/StealthStackPrincipal.h`) apart from its own principal, which still decides the wrappers, the Xrays and the access to the DOM. `StealthSetHybridXrays` (the hook of automation/hybrid-xrays in Sandbox.cpp, with the sandbox and the principal as arguments) sets it once through `StealthSetRealmStackPrincipals` (defined in `StealthStackFrames.h`); `StealthDropStackPrincipal` gives it back first in `Realm::destroy`. The readers are templates in `js/src/vm/StealthStackPrincipal.h` (which `Realm.h` includes, so a file that includes `Realm.h` has them with no include line of its own), except `StealthCallerSeenBy`, which is in `js/src/vm/StealthStackObserver.h`: `StealthTagPrincipals(realm)` is the principal a frame is tagged with when a stack is captured (`SavedStacks::insertFrames`, and the frame iterator's subsumption test); `StealthObserverPrincipals(cx, realm)` is the principal a stack string or a frame is read with (the three sites of ErrorObject.cpp); `StealthCallerSeenBy(cx, caller)` answers null for the `.caller` of a function whose realm has a stack principal the reader does not subsume. Each answers Mozilla's own value for a realm that has no stack principal. The hooks wrap the realm (`StealthObserverPrincipals(cx, cx->realm())->principals()`), so Mozilla's `->principals()` stays on its line and no local of Mozilla's function is passed. The location an Error carries (fileName, lineNumber, columnNumber) and the string Error.captureStackTrace writes are snapshots that any reader gets, so they are taken with the realm's own principal, the page's: world code reading its own `error.fileName` now sees the first page-visible frame (the page function that called into the world, or an empty fileName when none did), not the world's frame; `error.stack` and the other stack strings stay filtered when they are read, so the world still sees its own frames there.

## Hooks in Mozilla files

All in `js/src/vm/SavedStacks.cpp`:

- Registration: `#include "vm/StealthStackFrames.h"` in a block of ours after Mozilla's includes.
- Wrap of a call, in `js::BuildStackString`, the two places where the walk takes a frame to show: Mozilla's calls with the called name replaced and the arguments as they are. `UnwrapSavedFrame(cx, principals, stack, ...)` of the first frame becomes `StealthUnwrapVisibleFrame(cx, principals, stack, ...)`, and `js::GetFirstSubsumedFrame(cx, principals, parent, ...)` of the next frame becomes `StealthFirstVisibleFrame(cx, principals, parent, ...)`. Each gives back the first frame that is not Juggler's, so no local is passed and Mozilla's loop never meets a frame of Juggler's.
- Wrap of an expression, in the V8 case of the `switch (format)`: Mozilla's `!nextFrame`, the last argument of `FormatV8StackFrame`, is wrapped in `StealthIsLastFrame(!nextFrame)`.

Port note: the two renamed calls must stay where Mozilla's walk takes the first frame and the next frame, with the arguments Mozilla passes; the wrapped `!nextFrame` must stay the last-frame argument of the V8 format; if Mozilla changes how the walk advances, the async flag that the two functions give back must follow.

The stack principal, in `js/src/vm`:
- `Realm.h`: `#include "vm/StealthStackPrincipal.h"` in a block of ours after Mozilla's includes, and the member `StealthStackPrincipal mStealthStack;` after `setPrincipals` (member).
- `gc/GC.cpp`: `StealthDropStackPrincipal(mStealthStack, gcx);` as the first statement of `Realm::destroy` (notice).
- `ErrorObject.cpp`: three wrap-expressions and no include line, the realm of each `...->principals()` replaced by `StealthObserverPrincipals(cx, <realm>)` in `ErrorObject::getStack_impl`, `ComputeStackString` and `ErrorReportBuilder::populateUncaughtExceptionReportUTF8VA`.
- `FrameIter.cpp`: the include, and `FrameIter::principalsSubsumeFrame` compares with `StealthTagPrincipals(realm())->principals()`.
- `JSFunction.cpp`: the include, and `CallerGetterImpl` reads `StealthCallerSeenBy(cx, CheckedUnwrapStatic(caller))`.
- `SavedStacks.cpp`: `SavedStacks::insertFrames` tags a frame with `StealthTagPrincipals(iter.realm())->principals()`.
Port note: each wrapped `->principals()` must stay on the line of the realm Mozilla reads at that site, and the readers of the principal a frame is tagged with (insertFrames, principalsSubsumeFrame) must name the same realm as before.

- Registration of the gtest: `UNIFIED_SOURCES += ["TestStealthStackFrames.cpp"]` in `dom/base/test/gtest/moz.build`, one line of ours after Mozilla's list.

The suite `StealthStackFrames` must be in the default `gtest_filter` of release.yml (`StealthStackFrames.*`).

## Our own files

- `js/src/vm/StealthStackFrames.h`
- `js/src/vm/StealthStackObserver.h`
- `js/src/vm/StealthStackPrincipal.h`
- `dom/base/test/gtest/TestStealthStackFrames.cpp`
