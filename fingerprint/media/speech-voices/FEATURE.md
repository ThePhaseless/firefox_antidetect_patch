# fingerprint/media/speech-voices

Category: spoof
Prefs: zoom.stealth.voices.list
Test: gtest:StealthSpeechVoices.TheServiceHoldsTheListInTheRegistryAsTheVoicesOfSapi, gtest:StealthSpeechVoices.AChangeOfTheListIsOneNoticeAndTheSameListIsNone, gtest:StealthSpeechVoices.AServiceOfTheHostPublishesNothingWhileAListIsDeclared, gtest:StealthSpeechVoices.TheCategoryHoldsOnlyTheBackendsWeKnow, wrapper:tests/test_voices_e2e.py::test_the_voices_are_retail_windows_in_its_order_and_none_is_the_default, wrapper:tests/test_voices_e2e.py::test_the_voice_uri_is_the_retail_form_and_an_empty_list_falls_to_the_registry, wrapper:tests/test_voices_as_retail_e2e.py::test_the_voices_are_the_declared_ones_in_the_declared_order_with_the_retail_uri_no_default_and_all_local, wrapper:tests/test_speak_of_a_declared_voice_ends_as_retail_on_windows_and_as_error_on_linux_e2e.py::test_speak_of_a_declared_voice_ends_as_retail_on_windows_and_as_error_on_linux (the difference of Linux below)

## What it does

With `zoom.stealth.voices.list` non-empty, the voices of the speech synthesis are the declared ones, born once in the registry of the main process, where SAPI adds the voices of Windows: `urn:moz-tts:sapi:NAME?LANG`, `name`, `lang`, `localService` as declared, `default` false. Mozilla's registry, its IPC to the content processes and the content classes (`SpeechSynthesis.cpp`, `SpeechSynthesisVoice.cpp`, unchanged from the tag) do the rest: a page reads 0 voices at the first `getVoices()` of a new content process and one `voiceschanged` after a real round trip to the main process, as the retail does. Entries are comma-separated `NAME|LANG|D|L` (D = default 0|1, L = local 0|1). With the pref empty nothing of ours runs: the registry is not born at launch and the engine is stock Firefox.

A change of the pref while the browser runs is the series of the registry: the common prefix of the old and new list stays, `RemoveVoice` for the rest of the old, `AddVoice` for the rest of the new, then one `NotifyVoicesChanged`; the same list says nothing.

`speak()` stays as it was: the host's speech service speaks (`StealthSpeechService::Speak` forwards the utterance, with the same task, to a voice of the host with the same language tag, else the same primary subtag, else the first; with no voice of the host it fails with `NS_ERROR_FAILURE` and the page reads `error`). The voice and the timing that speak are the host's.

## Hooks in Mozilla files

All hooks are one line with the marker on the line.

- `dom/media/webspeech/synth/moz.build`: `DIRS += ["stealth"]` after the `speechd` block.
- `dom/media/webspeech/synth/nsSynthVoiceRegistry.cpp`: registration (`#include "mozilla/dom/StealthSpeechService.h"`); guards as the first statement of `AddVoice` (`if (StealthDivertHostVoice(...)) return NS_OK;`: with a list declared, the voice of a host service goes to the table of our service and not to the registry) and of `NotifyVoicesChanged` (`if (StealthHostNotifySuppressed()) return NS_OK;`: the notice of a host service does not go out; ours does). Both predicates are false outside the main process and with no list declared.

- `dom/base/test/gtest/moz.build`: our gtest.

## Our files

- `dom/media/webspeech/synth/stealth/` (`StealthSpeechService.cpp/.h`, `components.conf`, `moz.build`): the service in the main process, registered in the categories `speech-synth-started` (like SAPI) and `profile-after-change` (the registry of the main process is born at launch, which is the state a page reads as the retail's warm main process). It reads the pref in the main process, parses it, holds the host voices it diverted, and picks the host voice for `Speak`. `StealthPickHostVoice` is a pure function.
- `dom/base/test/gtest/TestStealthSpeechVoices.cpp`: the parser, the difference between two lists, the choice of the host voice, the service on the real registry, `Speak` and the categories.

## Shape

chosen: hooks=5 files=3 removed=0 conflicts=0; our service removes the host voices from the registry after they are added: hooks=2 files=2 removed=0 conflicts=0; why the pages can read the voices of the host before they are removed.

The other shape keeps only the lines in synth/moz.build and in the gtest moz.build: our service would call RemoveVoice for each voice of the host and leave nsSynthVoiceRegistry.cpp as it is.
AddVoice and NotifyVoicesChanged of nsSynthVoiceRegistry send each voice and each notice to the content processes at once, and SpeechDispatcherService registers its voices from its "speechd init" thread at any later time.
A removal after the fact leaves a page with host names in getVoices() and more than one voiceschanged; the guards stop both before anything is sent.
