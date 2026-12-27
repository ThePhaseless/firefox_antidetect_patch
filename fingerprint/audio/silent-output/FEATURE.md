# fingerprint/audio/silent-output

Category: spoof
Prefs: zoom.stealth.audio.start_delay_min_ms, zoom.stealth.audio.start_delay_max_ms (read with the declared rate `media.cubeb.force_sample_rate`, channel count and latency)
Test: wrapper `tests/test_audio_plays_without_a_device_e2e.py`; gtest `StealthSilentCubeb.*`

## What it does

On a host without an audio output device a retail Windows PC does not exist, so a page must not see one: with a declared output and no device, `AudioContext` runs, `currentTime` advances, `<audio>` plays and ends. After `cubeb_init`, `StealthSilentCubeb` replaces the context's operations with a silent output that asks for data and advances its position as a WASAPI shared stream does. It acts only when the output is declared and the host reports no output device; otherwise Firefox keeps its own backend.

The sample rate a page reads is declared with Firefox's own `media.cubeb.force_sample_rate`, which `CubebUtils::PreferredSampleRate` answers before the fingerprint-resistance rate and before asking a device, with no code of ours; the silent output answers the same pref. From a page: `tests/test_audio_sample_rate_is_declared_e2e.py`.

The first stream of a process takes a time to start drawn uniformly between the two prefs, as the first WASAPI stream of a process does on retail (137 to 552 ms measured at each launch of one PC; the later ones 5 to 17 ms). The wait is in the audio thread and closing does not wait for it. -1 in either pref is no delay.

Limit: a device plugged in after the context was created is not picked up: the process stays silent until the browser restarts.

## Hooks in Mozilla files

- `dom/media/CubebUtils.cpp`: the include, and one call after `cubeb_init` in `GetCubebUnlocked`. Red without it: the wrapper test on a host without a device.
- `dom/media/gtest/moz.build`: registers the gtest.
- `dom/media/moz.build`: builds `StealthSilentCubeb.cpp` on its own, because it defines `struct cubeb` as MockCubeb does.

## Our own files

- `dom/media/StealthSilentCubeb.cpp`
- `dom/media/StealthSilentCubeb.h`
- `dom/media/gtest/TestStealthSilentCubeb.cpp`

`kSilentOps` is initialised by position: it follows the order of `cubeb_ops` in `media/libcubeb/src/cubeb-internal.h`, and a port checks that order.

## Shape

chosen: hooks=4 files=3 removed=0 conflicts=0; the call inside libcubeb's `cubeb_init`: hooks=4 files=3 removed=0 conflicts=0; why it costs the same and puts two of our lines in a vendored copy of libcubeb, which an update of that library replaces.

The other shape is an include and one call at the end of a successful `cubeb_init` in `media/libcubeb/src/cubeb.c`, with the silent output still in our own file, in place of the two lines in `dom/media/CubebUtils.cpp`. `cubeb.c` is C, so our C++ file, which reads the declared values through `StaticPrefs`, would also need a C entry point, and with the audio sandbox the call would run in the audio server while `GetCubebUnlocked` connects through `audioipc2_client_init`. A Firefox preference alone does not do it: `media.cubeb.backend` only picks among the backends of libcubeb, and none of them runs without a device.
