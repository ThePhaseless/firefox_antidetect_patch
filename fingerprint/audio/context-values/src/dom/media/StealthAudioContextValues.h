/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DOM_MEDIA_STEALTHAUDIOCONTEXTVALUES_H_
#define DOM_MEDIA_STEALTHAUDIOCONTEXTVALUES_H_

#include <stdint.h>

#include "mozilla/Atomics.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "mozilla/TimeStamp.h"

// The two values of the audio output that Firefox reads from the audio
// backend (cubeb), declared by the launcher instead. Each function returns
// true and the value to report when its pref is > 0; when it returns false
// nothing is declared and Mozilla's own computation runs.

// The latency of the output stream (AudioCallbackDriver::AudioOutputLatency),
// where Firefox asks the backend; AudioContext.outputLatency and
// getOutputTimestamp follow from it. zoom.stealth.audio.output_latency_ms is in
// milliseconds.
//   aStreamStarted and aQueryResult: a started stream answered the latency
//     question.
//   aStreamState and aFallbackState: no stream could be opened (a machine
//     without an audio device), so the fallback driver iterates the graph; a PC
//     with a device has one, so it reads the declared value too.
// Otherwise the stream has not started yet, and Firefox reads 0 there.
template <typename StreamState, typename FallbackState>
inline bool StealthAudioOutputLatency(
    bool aStreamStarted, int aQueryResult,
    const mozilla::Atomic<StreamState>& aStreamState,
    const mozilla::Atomic<FallbackState>& aFallbackState,
    mozilla::TimeDuration* aOut) {
  int32_t latency_ms =
      mozilla::StaticPrefs::zoom_stealth_audio_output_latency_ms();
  if (latency_ms <= 0) {
    return false;
  }
  bool answered = aStreamStarted && !aQueryResult;
  bool failed = aStreamState == StreamState::None &&
                aFallbackState != FallbackState::None;
  *aOut = mozilla::TimeDuration::FromSeconds(
      answered || failed ? latency_ms / 1000.0 : 0.0);
  return true;
}

// The channels of the output device (CubebUtils::MaxNumberOfChannels), where
// Firefox asks the host: AudioDestinationNode.maxChannelCount of a realtime
// context and the channels of the real stream follow from it; an
// OfflineAudioContext never reads it, as in Firefox.
inline bool StealthAudioMaxChannelCount(uint32_t* aOut) {
  int32_t ch = mozilla::StaticPrefs::zoom_stealth_audio_max_channel_count();
  if (ch > 0) {
    *aOut = (uint32_t)ch;
    return true;
  }
  return false;
}

#endif  // DOM_MEDIA_STEALTHAUDIOCONTEXTVALUES_H_
