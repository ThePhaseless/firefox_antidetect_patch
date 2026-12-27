# fingerprint/media/enumeration

Category: spoof
Prefs: zoom.stealth.media.enumeration_ms
Test: wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_the_first_enumeration_takes_the_declared_time, wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_the_engine_waits_the_declared_time_and_never_asks_the_host, wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_the_enumeration_with_no_declaration_does_not_wait_and_asks_the_host, wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_the_camera_only_enumeration_never_asks_the_host_speakers, wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_a_declared_session_reports_no_device_change_and_answers_the_outputs_as_one_without_speakers, gtest:StealthMediaEnumeration.WithADeclarationTheCallbackRunsLaterWithTheSameValue

## What it does

With `zoom.stealth.media.enumeration_ms` declared, the host's devices are not asked: the enumeration backend of
`MediaEngineWebRTC` asks neither the machine's device layer nor its speakers, and the first `enumerateDevices` of
the session resolves after the declared time, the same on every host. The list is then kept as Firefox keeps it,
so only the first one waits, as on a real machine. With the pref at 0 nothing changes: the host is asked and the
list resolves at once. The cameras and microphones a page sees are the fake ones the core declares
(`media.navigator.streams.fake`).

All the logic is in `dom/media/StealthMediaEnumeration.h`: `StealthHostDevicesMayBeAsked` and
`StealthHostSpeakersMayBeAsked` (the same answer, each in its own log line, "host devices asked: yes|no" and
"host speakers asked: yes|no") and `StealthDeclaredEnumeration` (the declared wait: it takes Mozilla's resolve
callback and returns the callback to hand to `Then`; it logs "declared wait: N ms"). The logs are
`MOZ_LOG=StealthMediaEnumeration:4`, for tests that must not depend on the load of the machine.

## Limits

- A declared session has no audio output: `selectAudioOutput` rejects `NotFoundError` and `setSinkId` of an
  unknown id rejects `NotFoundError`, as on a machine without speakers, also where the PC has them
  (wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_a_declared_session_reports_no_device_change_and_answers_the_outputs_as_one_without_speakers).
- A declared session reports no `devicechange` (same test).

## Hooks in Mozilla files

- `dom/media/MediaManager.cpp`: the include, in a block of ours after Mozilla's (registration);
  `MediaManager::GetPhysicalDevices`: Mozilla's resolve callback of the `Then` stays as written, handed to `Then`
  inside `StealthDeclaredEnumeration(...)` (wrap-expression: one line of ours before the lambda and `}),` after
  it). The callback runs on the same event-loop hop as Mozilla's and reads the pref there: at 0 it calls
  Mozilla's callback at once, above 0 after `NS_DelayedDispatchToCurrentThread`. Test:
  wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_the_first_enumeration_takes_the_declared_time.
- `dom/media/webrtc/MediaEngineWebRTC.cpp`: the include, and two guards: `if (!StealthHostDevicesMayBeAsked())
  return;` first statement of the constructor, and `if (!StealthHostSpeakersMayBeAsked()) return;` first statement
  of `EnumerateSpeakerDevices`. Tests: wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_the_engine_waits_the_declared_time_and_never_asks_the_host,
  wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_the_enumeration_with_no_declaration_does_not_wait_and_asks_the_host,
  wrapper:tests/test_the_device_enumeration_takes_the_declared_time_e2e.py::test_the_camera_only_enumeration_never_asks_the_host_speakers.
- `dom/media/gtest/moz.build`: our gtest.

## Shape

chosen: hooks=7 files=3 removed=1 conflicts=0; a wait step in the promise chain of GetPhysicalDevices: hooks=6 files=3 removed=0 conflicts=0; why the first listing would take one more turn of the event loop, which changes a time.

The other shape would add `->Then(...)` of ours before Mozilla's callback in MediaManager::GetPhysicalDevices (dom/media/MediaManager.cpp).
Each Then dispatches its callback to the event loop again.
