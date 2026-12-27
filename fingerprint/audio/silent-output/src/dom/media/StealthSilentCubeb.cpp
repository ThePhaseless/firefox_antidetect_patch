/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthSilentCubeb.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "../../media/libcubeb/src/cubeb-internal.h"
#include "mozilla/RandomNum.h"
#include "mozilla/StaticPrefs_media.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "nsProxyRelease.h"

namespace {

using Clock = std::chrono::steady_clock;

// The shared-mode engine period of Windows.
constexpr std::chrono::milliseconds kPeriod(10);
// IAudioClient::GetBufferSize of a shared stream on retail: 1056 frames at
// 48 kHz, that is 22 ms (oss-invisible/RetailCaptures,
// notes/audio-output-latency.md).
constexpr uint32_t kBufferMs = 22;

// Set once a stream of this process has started.
std::atomic<bool> sStarted{false};

std::chrono::milliseconds TakeStartDelay() {
  if (sStarted.exchange(true)) {
    return std::chrono::milliseconds(0);
  }
  const int32_t low = std::max(
      0, int32_t(mozilla::StaticPrefs::zoom_stealth_audio_start_delay_min_ms()));
  const int32_t high = std::max(
      low,
      int32_t(mozilla::StaticPrefs::zoom_stealth_audio_start_delay_max_ms()));
  return std::chrono::milliseconds(
      low + int32_t(mozilla::RandomUint64OrDie() % uint64_t(high - low + 1)));
}

extern cubeb_ops const kSilentOps;

}  // namespace

struct cubeb {
  cubeb_ops const* ops;
};

struct cubeb_stream {
  // cubeb.c reads these two, in this order.
  cubeb* context;
  void* userPtr;

  cubeb_data_callback dataCallback = nullptr;
  cubeb_state_callback stateCallback = nullptr;
  uint32_t rate = 0;
  size_t frameBytes = 0;

  std::mutex mutex;
  std::condition_variable wake;
  std::thread thread;
  bool running = false;
  // Frames taken from the data callback.
  uint64_t written = 0;
  // Frames played before the last start, and the instant of that start.
  uint64_t playedBefore = 0;
  Clock::time_point startedAt;
  // Waited by the thread before it takes the first frames.
  std::chrono::milliseconds startDelay{0};

  uint64_t PositionLocked() const {
    if (!running) {
      return playedBefore;
    }
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        Clock::now() - startedAt)
                        .count();
    return std::min<uint64_t>(written,
                              playedBefore + uint64_t(us) * rate / 1000000);
  }

  void Run() {
    const uint32_t first = uint32_t(uint64_t(rate) * kBufferMs / 1000);
    const uint32_t period = uint32_t(uint64_t(rate) * kPeriod.count() / 1000);
    std::vector<uint8_t> buffer(size_t(std::max(first, period)) * frameBytes);
    uint32_t ask = first;
    std::unique_lock<std::mutex> lock(mutex);
    if (startDelay.count()) {
      // A stop ends the wait at once.
      wake.wait_for(lock, startDelay, [this] { return !running; });
      startedAt = Clock::now();
    }
    Clock::time_point next = startedAt;
    while (running) {
      lock.unlock();
      const long got =
          dataCallback(this, userPtr, nullptr, buffer.data(), long(ask));
      lock.lock();
      if (got < 0) {
        playedBefore = PositionLocked();
        running = false;
        lock.unlock();
        stateCallback(this, userPtr, CUBEB_STATE_ERROR);
        return;
      }
      written += uint64_t(got);
      if (uint32_t(got) < ask) {
        // Drained: the frames already taken are still to be heard.
        while (running && PositionLocked() < written) {
          wake.wait_for(lock, std::chrono::milliseconds(1));
        }
        if (running) {
          playedBefore = written;
          running = false;
          lock.unlock();
          stateCallback(this, userPtr, CUBEB_STATE_DRAINED);
        }
        return;
      }
      next += kPeriod;
      wake.wait_until(lock, next, [this] { return !running; });
      ask = period;
    }
  }

  void Halt() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      playedBefore = PositionLocked();
      running = false;
    }
    wake.notify_all();
    if (thread.joinable()) {
      thread.join();
    }
  }
};

namespace {

int SilentInit(cubeb** aContext, char const*) {
  *aContext = new cubeb{&kSilentOps};
  return CUBEB_OK;
}

char const* SilentBackendId(cubeb*) { return "wasapi"; }

int SilentMaxChannelCount(cubeb*, uint32_t* aChannels) {
  *aChannels = uint32_t(std::max(
      1, mozilla::StaticPrefs::zoom_stealth_audio_max_channel_count()));
  return CUBEB_OK;
}

int SilentMinLatency(cubeb*, cubeb_stream_params aParams, uint32_t* aFrames) {
  *aFrames = uint32_t(uint64_t(aParams.rate) * kPeriod.count() / 1000);
  return CUBEB_OK;
}

int SilentPreferredRate(cubeb*, uint32_t* aRate) {
  *aRate = std::max<uint32_t>(
      1, mozilla::StaticPrefs::media_cubeb_force_sample_rate());
  return CUBEB_OK;
}

int SilentEnumerate(cubeb*, cubeb_device_type,
                    cubeb_device_collection* aCollection) {
  aCollection->device = nullptr;
  aCollection->count = 0;
  return CUBEB_OK;
}

int SilentCollectionDestroy(cubeb*, cubeb_device_collection*) {
  return CUBEB_OK;
}

void SilentDestroy(cubeb* aContext) { delete aContext; }

int SilentStreamInit(cubeb* aContext, cubeb_stream** aStream, char const*,
                     cubeb_devid, cubeb_stream_params* aInput, cubeb_devid,
                     cubeb_stream_params* aOutput, unsigned int,
                     cubeb_data_callback aData, cubeb_state_callback aState,
                     void* aUser) {
  // Output only: a host without speakers has no microphone either.
  if (aInput || !aOutput || !aOutput->rate || !aOutput->channels) {
    return CUBEB_ERROR_DEVICE_UNAVAILABLE;
  }
  cubeb_stream* stream = new cubeb_stream{aContext, aUser};
  stream->dataCallback = aData;
  stream->stateCallback = aState;
  stream->rate = aOutput->rate;
  const bool isFloat = aOutput->format == CUBEB_SAMPLE_FLOAT32LE ||
                       aOutput->format == CUBEB_SAMPLE_FLOAT32BE;
  stream->frameBytes =
      (isFloat ? sizeof(float) : sizeof(int16_t)) * aOutput->channels;
  *aStream = stream;
  return CUBEB_OK;
}

void SilentStreamDestroy(cubeb_stream* aStream) {
  aStream->Halt();
  delete aStream;
}

int SilentStreamStart(cubeb_stream* aStream) {
  {
    std::lock_guard<std::mutex> lock(aStream->mutex);
    if (aStream->running) {
      return CUBEB_OK;
    }
  }
  // A thread that ended by draining is still to be joined.
  if (aStream->thread.joinable()) {
    aStream->thread.join();
  }
  aStream->stateCallback(aStream, aStream->userPtr, CUBEB_STATE_STARTED);
  {
    std::lock_guard<std::mutex> lock(aStream->mutex);
    aStream->running = true;
    aStream->startDelay = TakeStartDelay();
    aStream->startedAt = Clock::now();
  }
  aStream->thread = std::thread([aStream] { aStream->Run(); });
  return CUBEB_OK;
}

int SilentStreamStop(cubeb_stream* aStream) {
  aStream->Halt();
  aStream->stateCallback(aStream, aStream->userPtr, CUBEB_STATE_STOPPED);
  return CUBEB_OK;
}

int SilentStreamPosition(cubeb_stream* aStream, uint64_t* aPosition) {
  std::lock_guard<std::mutex> lock(aStream->mutex);
  *aPosition = aStream->PositionLocked();
  return CUBEB_OK;
}

int SilentStreamLatency(cubeb_stream* aStream, uint32_t* aFrames) {
  const int32_t ms =
      mozilla::StaticPrefs::zoom_stealth_audio_output_latency_ms();
  *aFrames = uint32_t(uint64_t(aStream->rate) * std::max(0, ms) / 1000);
  return CUBEB_OK;
}

int SilentStreamInputLatency(cubeb_stream*, uint32_t*) {
  return CUBEB_ERROR_NOT_SUPPORTED;
}

int SilentStreamVolume(cubeb_stream*, float) { return CUBEB_OK; }

int SilentStreamName(cubeb_stream*, char const*) { return CUBEB_OK; }

int SilentStreamCurrentDevice(cubeb_stream*, cubeb_device** const) {
  return CUBEB_ERROR_NOT_SUPPORTED;
}

int SilentStreamInputMute(cubeb_stream*, int) {
  return CUBEB_ERROR_NOT_SUPPORTED;
}

int SilentStreamInputParams(cubeb_stream*, cubeb_input_processing_params) {
  return CUBEB_ERROR_NOT_SUPPORTED;
}

int SilentInputParams(cubeb*, cubeb_input_processing_params* aParams) {
  *aParams = CUBEB_INPUT_PROCESSING_PARAM_NONE;
  return CUBEB_OK;
}

int SilentDeviceDestroy(cubeb_stream*, cubeb_device*) {
  return CUBEB_ERROR_NOT_SUPPORTED;
}

int SilentDeviceChanged(cubeb_stream*, cubeb_device_changed_callback) {
  return CUBEB_ERROR_NOT_SUPPORTED;
}

// No device ever appears or goes.
int SilentCollectionChanged(cubeb*, cubeb_device_type,
                            cubeb_device_collection_changed_callback, void*) {
  return CUBEB_OK;
}

cubeb_ops const kSilentOps = {
    SilentInit,
    SilentBackendId,
    SilentMaxChannelCount,
    SilentMinLatency,
    SilentPreferredRate,
    SilentInputParams,
    SilentEnumerate,
    SilentCollectionDestroy,
    SilentDestroy,
    SilentStreamInit,
    SilentStreamDestroy,
    SilentStreamStart,
    SilentStreamStop,
    SilentStreamPosition,
    SilentStreamLatency,
    SilentStreamInputLatency,
    SilentStreamVolume,
    SilentStreamName,
    SilentStreamCurrentDevice,
    SilentStreamInputMute,
    SilentStreamInputParams,
    SilentDeviceDestroy,
    SilentDeviceChanged,
    SilentCollectionChanged,
};

}  // namespace

void StealthSilentCubebResetStartDelayForTests() { sStarted = false; }

cubeb* StealthSilentCubebContext() {
  cubeb* context = nullptr;
  SilentInit(&context, nullptr);
  return context;
}

bool StealthSilentCubebTakesOver(
    mozilla::StaticRefPtr<mozilla::CubebUtils::CubebHandle>& aHandle) {
  if (mozilla::StaticPrefs::zoom_stealth_audio_output_latency_ms() <= 0) {
    return false;
  }
  uint32_t channels = 0;
  if (aHandle &&
      cubeb_get_max_channel_count(aHandle->Context(), &channels) == CUBEB_OK &&
      channels) {
    return false;
  }
  // The real context is released off the lock the caller holds.
  if (RefPtr<mozilla::CubebUtils::CubebHandle> real = aHandle.forget()) {
    NS_ReleaseOnMainThread("StealthSilentCubeb", real.forget());
  }
  aHandle = new mozilla::CubebUtils::CubebHandle(StealthSilentCubebContext());
  return true;
}
