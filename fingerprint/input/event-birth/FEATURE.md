# fingerprint/input/event-birth

Category: spoof
Prefs: none read directly
Test: gtest suites StealthKeyBirthScope.*, StealthInputEventBirth.*, StealthBirthOrder.*, StealthKeyBirthDoor.* (dom/base/test/gtest/TestStealthInputEventBirth.cpp, in the
candidate filter), among them the ones on a real TextInputProcessor (TheMemberOfTheProcessorHasTheShapeOfTheDeclaration,
SetNextKeyBirthOfARealProcessorDeclaresTheNextKeyAndTheScopeTakesIt) and on the mouse hook (TheMouseHookTakesTheDeclaredLatencyAndStampsTheEvent);
the node tests juggler/tests/key_event_is_born_in_the_past_not_delayed.test.mjs (the only entries that deliver a key open the scope first, the only
stamps are those of the two copies, the only definition of setNextKeyBirth is ours) and
juggler/tests/a_key_is_born_in_the_parent_right_before_it_is_sent.test.mjs (the parent decides the birth of a key, the content process declares it); the wrapper e2e
tests/test_input_is_born_before_the_page_sees_it_e2e.py (keys, moves, wheel, compositionstart and compositionend)

## What it does

A synthetic key or mouse movement is born in the past, as one of a real system is: the caller declares the instant of its birth, in milliseconds since
the creation of the process (the clock of `ChromeUtils.now()`), and that instant is its `timeStamp`, never later than the present. No distance from
now crosses to the engine, so a pause between the caller and the stamp does not move the birth. Every birth is decided once, in the parent process,
and the births of one window never go backwards (keys, mouse and wheel of a window are one ordered stream; two windows are two streams). Nothing is added to the
web-exposed KeyboardEventInit. The logic lives in `dom/base/StealthInputEventBirth.{h,cpp}`.

- Keys: the parent asks the door of the window for the birth (`nsIDOMWindowUtils.jugglerKeyBirth(birthMs)`, automation/input) right before it sends the command, and
  gets it as ticks of the engine's clock (0: none declared); the content process gives those ticks to
  `nsITextInputProcessor.setNextKeyBirth(birthTicks, pageId)` (chrome only), which stores them for the NEXT key in the processor's private field
  `mStealthKeyBirth` (`TextInputProcessor::SetNextKeyBirth` is defined in `StealthInputEventBirth.cpp`: it asserts the chrome caller and stores). The content
  process computes nothing from its own clock.
  `keydown()`, `keyup()` and `commitCompositionWith()` each open a `StealthKeyBirthScope` as their first statement, passing the field: the scope takes
  the birth (one use: it is cleared) and holds the birth for the whole call. `KeydownInternal()` and `KeyupInternal()` stamp their local copy of the
  key event right after `keyEvent.mMessage = ...`; `TextEventDispatcher` copies the stamp with `AssignKeyEventData` and the keypress events are copies of
  the keydown, so every key event of the call carries the birth. With no birth declared the scope holds no birth and the stamp does nothing. On `commitCompositionWith()`, which is how
  text is inserted, the composition is committed with `StealthKeyBirthScope::StealthEventTime()`, the birth of the call or null, so compositionstart,
  compositionupdate, text and compositionend are born with its keys. Known limit: `beforeinput` and `input` keep the time of their delivery, as an
  editor's input event does for a key.
- Mouse and wheel: the door of Juggler (automation/input) declares the birth of the one event it is about to send in a
  `StealthDeclaredBirthScope`; the hook takes it once, so no method or dictionary of Mozilla carries it. `nsContentUtils::SynthesizeMouseEvent`
  stamps its local event after the last statement of Mozilla that writes it and before the dispatch calls
  (`StealthSetMouseEventBirth(event, aPresShell)`); `nsDOMWindowUtils::SendWheelEvent` stamps its local wheel event before its dispatch
  (`StealthSetWheelEventBirth(wheelEvent, GetDocument())`, which keeps the wheel ticks of the event with no birth declared as well).

## Hooks in Mozilla files

- `dom/base/TextInputProcessor.cpp`: one include in a block of ours; `StealthKeyBirthScope stealthBirth(mStealthKeyBirth);` as the first statement of
  `Keydown(Event*, ...)`, `Keyup(Event*, ...)` and `CommitCompositionWith(...)` (a notice: it only takes the birth of the field it is given and holds
  the birth until the method returns; the two release assertions of Mozilla that follow it read nothing of it and end the process when they fail; the
  private field is passed, no `friend`); two anchors `StealthKeyBirthScope::Stamp(keyEvent);` after `keyEvent.mMessage = eKeyDown;` (KeydownInternal) and
  `keyEvent.mMessage = eKeyUp;` (KeyupInternal): they change the local copy of the const parameter that Mozilla uses afterwards, and a guard or wrap
  cannot reach it.
  One line of Mozilla's is written again, in `CommitCompositionInternal`: `CommitComposition(status, aCommitString, ...)` takes the event time as its
  third argument, which it already accepts.
- `dom/base/TextInputProcessor.h`: the member `mStealthKeyBirth`, an anonymous struct `{ double mBirthTicks; uint64_t mPageId; }` (no include in an
  exported header), after `mModifierKeyDataArray`; a gtest holds it to the shape of `StealthKeyBirth` of our header.
- `dom/interfaces/base/nsITextInputProcessor.idl`: the method `setNextKeyBirth` after `keyup` (chrome-only builtin-class XPCOM interface, no numbered
  space of Mozilla touched).
- `dom/base/nsDOMWindowUtils.cpp`: one include in a block of ours (shared with `StealthJugglerInput.h` of automation/input) and the anchor
  `StealthSetWheelEventBirth(wheelEvent, GetDocument());` after `wheelEvent.mFlags.mIsSynthesizedForTests = true;`: it stamps the local event
  before the dispatch, and `GetDocument()` is a protected member, so the template cannot take `this`.
- `dom/base/nsContentUtils.cpp`: one include in a block of ours (shared with `StealthJugglerEventId.h` of automation/input, which keeps its marker) and
  the anchor `StealthSetMouseEventBirth(mouseOrPointerEvent, aPresShell);` after the `mMovementX.WasPassed()` block of
  `SynthesizeMouseEvent`. The two other hooks of this function (`StealthSetJugglerId`, `StealthJugglerNotAsyncSynthesized`) belong to automation/input.
- `dom/base/moz.build` (`UNIFIED_SOURCES += ["StealthInputEventBirth.cpp"]`) and `dom/base/test/gtest/moz.build` (`UNIFIED_SOURCES +=
  ["TestStealthInputEventBirth.cpp"]`), after the closing brackets, one line per owner folder (the gtest `moz.build` also holds the lines of the other folders, such as `TestStealthCallerObject.cpp` of automation/hybrid-xrays, which keep their own markers).
- No Mozilla line is removed in this folder; the call of `CommitComposition` above is the only one changed.

## Our own files

- `dom/base/StealthInputEventBirth.{h,cpp}`, `dom/base/test/gtest/TestStealthInputEventBirth.cpp`. The node test above is in automation/juggler.

## Shape

chosen: hooks=15 files=7 removed=1 conflicts=0; keep the key birth in a component of ours: hooks=14 files=5 removed=1 conflicts=0; why the state would belong to the thread and not to the object that makes the key.

The other shape would take the birth through an XPCOM observer with thread-local state instead of the method and member of TextInputProcessor (dom/base/TextInputProcessor.h and its idl).
Each TextInputProcessor keeps its own birth and page id and reads them when it builds the key.
