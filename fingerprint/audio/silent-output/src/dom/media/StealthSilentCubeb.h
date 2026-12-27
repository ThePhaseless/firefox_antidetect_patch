/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DOM_MEDIA_STEALTHSILENTCUBEB_H_
#define DOM_MEDIA_STEALTHSILENTCUBEB_H_

#include "CubebUtils.h"
#include "cubeb/cubeb.h"
#include "mozilla/StaticPtr.h"

// A PC with the declared speakers plays sound; a host without an audio server
// or device gives Firefox no output, so an AudioContext never runs and <audio>
// never advances. This cubeb backend plays into silence at the pace of a real
// WASAPI stream: a first fill of one buffer, then one device period every
// 10 ms, in frames of the stream's own (declared) rate. The first stream of
// the process starts as late as a first WASAPI stream does, a time drawn
// between the two declared ends (zoom.stealth.audio.start_delay_{min,max}_ms).

// Makes the next stream to start the first of the process again. For tests.
void StealthSilentCubebResetStartDelayForTests();

// A context of the silent backend; cubeb_destroy frees it.
cubeb* StealthSilentCubebContext();

// Puts the silent context into aHandle when an audio output is declared
// (zoom.stealth.audio.output_latency_ms > 0) and the handle has no output
// device. Returns true when it did.
bool StealthSilentCubebTakesOver(
    mozilla::StaticRefPtr<mozilla::CubebUtils::CubebHandle>& aHandle);

// The same, and marks the context as ready when it did.
template <typename State>
void StealthSilentCubeb(
    mozilla::StaticRefPtr<mozilla::CubebUtils::CubebHandle>& aHandle,
    State& aState, State aReady) {
  if (StealthSilentCubebTakesOver(aHandle)) {
    aState = aReady;
  }
}

#endif  // DOM_MEDIA_STEALTHSILENTCUBEB_H_
