# fingerprint/audio/context-values

Category: spoof
Prefs: zoom.stealth.audio.max_channel_count, zoom.stealth.audio.output_latency_ms
Test: gtest:StealthAudioOutput.TheOutputDeviceHasTheDeclaredChannels, gtest:StealthAudioOutput.AStartedStreamHasTheDeclaredLatency, gtest:StealthAudioOutput.AMachineWithoutADeviceHasTheDeclaredLatency; from a page, wrapper:tests/test_audio_context_values_are_declared_e2e.py::test_the_audio_context_answers_the_declared_latency_and_channel_count

## What it does

The channel count and the latency of the audio output are values Firefox asks the audio backend (cubeb) of the host. The launcher declares them with `zoom.stealth.audio.max_channel_count` and `zoom.stealth.audio.output_latency_ms` (milliseconds), and each is born where Firefox asks, so every reader of the output device inside the browser (the destination node, `outputLatency`, `getOutputTimestamp`, the decoders) gets the declared one. An `OfflineAudioContext` never asks the device: its channel count is the one the page asked for (`AudioContext::MaxChannelCount`), and `test_an_offline_context_has_the_channels_it_was_asked_for` holds it. With a pref <= 0 (the default) Mozilla's own computation runs unchanged.

Latency: it is what the output stream answers. Once there is a stream to ask, or when the machine can open none, the answer is the declared value; before the stream has started it is 0, as on retail.

Limit: on a machine without an audio output, the answer is 0 while a new attempt to open the stream is in flight.

The gtest of the machine without a device asks for the next iteration itself (`SetEnsureNextIteration` on the mock graph): the mock does not wake its driver. In the product the graph wakes it (`dom/media/MediaTrackGraph.cpp`, `OnDispatchedEvent`: every message to the graph, shutdown included), so the wait without an end exists only in the test.

## Hooks in Mozilla files

Own code in `dom/media/StealthAudioContextValues.h` (header only).

- `dom/media/CubebUtils.cpp`: the include, and a guard at the head of `MaxNumberOfChannels` that answers the declared channel count before the cubeb read. The pref is atomic because decoder and background threads call the function. Red without it: `TheOutputDeviceHasTheDeclaredChannels`.
- `dom/media/GraphDriver.cpp`: the include, and an anchor in `AudioCallbackDriver::AudioOutputLatency` after `cubeb_stream_get_latency`: the declared latency, when the stream answered or no stream can be opened. Main thread only. Red without it: `AStartedStreamHasTheDeclaredLatency`.
- `dom/media/gtest/moz.build`: registers the two gtests.

## Shape

chosen: hooks=6 files=3 removed=0 conflicts=0; declared values at the two page getters only: hooks=3 files=1 removed=0 conflicts=0; why it leaves the host's channel count in the audio graph and in the decoders.

The other shape wraps the two expressions of `dom/media/webaudio/AudioContext.cpp` that a page reads (`AudioContext::OutputLatency` and `AudioContext::MaxChannelCount`) and touches no other Mozilla file.
`CubebUtils::MaxNumberOfChannels` has other callers: `MediaTrackGraph::GetInstance` (`MediaTrackGraph.cpp`) gives a real-time graph that many output channels, and `IsDefaultPlaybackDeviceMono` (`VideoUtils.cpp`) makes the decoders downmix to mono. With the getters alone both would follow the host, so decoded audio a page analyses could differ from the declared machine.
